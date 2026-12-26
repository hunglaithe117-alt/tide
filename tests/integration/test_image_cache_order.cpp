// ImageCache: eviction never takes a file away from a read that was asked for first (T5.5 e), and
// the disk keeps the bytes as they were downloaded (D-004: the 1600 px limit is applied when the
// UI decodes them).
#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QSignalSpy>

#include <memory>

#include "net/http_fetcher.h"
#include "services/image_cache.h"
#include "support/local_http_fixture.h"
#include "support/storage_fixture.h"

namespace tide {
namespace {

using services::ImageCache;

struct Cache {
    Cache() { restart(); }
    void restart() {
        cache.reset();
        cache = std::make_unique<ImageCache>(fetcher, storage.settings(), directory());
    }
    QString directory() const { return storage.filePath(QStringLiteral("images")); }
    qsizetype files() const {
        return QDir(directory()).entryList(QDir::Files | QDir::Hidden).size();
    }
    void limit(int megabytes) {
        REQUIRE(storage.settings().set(QStringLiteral("cache.image_max_mb"), megabytes));
    }

    test::StorageFixture storage;
    test::LocalHttpFixture http;
    net::HttpFetcher fetcher{test::fixtureOptions()};
    std::unique_ptr<ImageCache> cache;
};

}  // namespace

TEST_CASE("an eviction asked for after a read never removes the file first", "[image_cache]") {
    Cache f;
    const QByteArray picture(1500 * 1024, 'p');
    f.http.route("/a.png", test::ScriptedRoute().respond(200, picture, "image/png"));

    for (int round = 1; round <= 10; ++round) {
        INFO(round);
        f.limit(2);
        QSignalSpy stored(f.cache.get(), &ImageCache::imageReady);
        f.cache->request(f.http.url("/a.png"));
        REQUIRE(test::waitFor([&] { return stored.size() == 1; }));
        f.cache->waitForDisk();
        REQUIRE(f.files() == 1);
        const int downloads = f.http.hits("/a.png");

        f.restart();  // Nothing is left in memory, so the next answer comes from the file.
        QSignalSpy ready(f.cache.get(), &ImageCache::imageReady);
        f.cache->request(f.http.url("/a.png"));
        f.limit(1);  // The only file no longer fits, while its read is still queued.
        REQUIRE(test::waitFor([&] { return ready.size() == 1; }));
        CHECK(ready.first().at(1).toByteArray() == picture);
        CHECK(f.http.hits("/a.png") == downloads);
        f.cache->waitForDisk();
        CHECK(f.files() == 0);
        f.restart();
    }
}

}  // namespace tide
