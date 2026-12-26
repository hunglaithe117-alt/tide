#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <memory>

#include "net/http_fetcher.h"
#include "services/image_cache.h"
#include "services/image_disk_cache.h"
#include "support/local_http_fixture.h"
#include "support/storage_fixture.h"

using namespace tide;
using services::ImageCache;
using services::ImageDiskCache;
using services::ImageRequest;

namespace {

QByteArray keyOf(char digit) {
    return QByteArray(64, digit);
}

// Every image the cache answered, in order. A failure has no bytes.
struct Answers {
    explicit Answers(ImageCache& cache) {
        QObject::connect(&cache, &ImageCache::imageReady, &context,
                         [this](const QUrl& url, const QByteArray& bytes) {
                             list.append({url, bytes});
                         });
        QObject::connect(&cache, &ImageCache::imageFailed, &context,
                         [this](const QUrl& url) { list.append({url, {}}); });
    }
    bool reach(int count) {
        return test::waitFor([&] { return list.size() >= count; });
    }
    QObject context;
    QList<QPair<QUrl, QByteArray>> list;
};

struct Cached {
    Cached() { restart(); }
    void restart() {
        cache.reset();
        cache = std::make_unique<ImageCache>(fetcher, storage.settings(), directory());
    }
    QString directory() const { return storage.filePath(QStringLiteral("images")); }
    QStringList files() const { return QDir(directory()).entryList(QDir::Files | QDir::Hidden); }

    void image(const QByteArray& path, const QByteArray& body,
               const QByteArray& type = "image/png") {
        http.route(path, test::ScriptedRoute().respond(200, body, type));
    }
    QByteArray get(const QByteArray& path, ImageRequest kind = ImageRequest::Automatic) {
        Answers answers(*cache);
        cache->request(http.url(path), kind);
        REQUIRE(answers.list.isEmpty());  // Never answers inside the call.
        REQUIRE(answers.reach(1));
        return answers.list.first().second;
    }

    test::StorageFixture storage;
    test::LocalHttpFixture http;
    net::HttpFetcher fetcher{test::fixtureOptions()};
    std::unique_ptr<ImageCache> cache;
};

}  // namespace

TEST_CASE("disk cache evicts the least recently used images", "[image_cache]") {
    QTemporaryDir dir;
    ImageDiskCache cache(dir.path());
    cache.setLimit(2 * 1024 * 1024);
    cache.scan();
    const QByteArray block(500 * 1024, 'x');
    for (const char digit : {'1', '2', '3', '4'}) cache.write(keyOf(digit), block);
    REQUIRE(cache.read(keyOf('1')).has_value());  // Now newer than 2 and 3.
    cache.write(keyOf('5'), block);
    cache.write(keyOf('6'), block);

    REQUIRE(cache.totalBytes() <= 2 * 1024 * 1024);
    REQUIRE_FALSE(cache.read(keyOf('2')).has_value());
    REQUIRE_FALSE(cache.read(keyOf('3')).has_value());
    for (const char kept : {'1', '4', '5', '6'}) REQUIRE(cache.read(keyOf(kept)) == block);
}

TEST_CASE("disk cache keeps its order and size across a restart", "[image_cache]") {
    QTemporaryDir dir;
    const QByteArray block(1000, 'x');
    {
        ImageDiskCache cache(dir.path());
        cache.setLimit(1'000'000);
        cache.scan();
        for (const char digit : {'1', '2', '3'}) cache.write(keyOf(digit), block);
        cache.read(keyOf('1'));
    }
    ImageDiskCache cache(dir.path());
    cache.setLimit(2200);
    cache.scan();
    REQUIRE(cache.totalBytes() == 2 * (1000 + 32));
    REQUIRE(cache.read(keyOf('1')) == block);
    REQUIRE_FALSE(cache.read(keyOf('2')).has_value());
}

TEST_CASE("disk cache deletes damaged files", "[image_cache]") {
    QTemporaryDir dir;
    ImageDiskCache cache(dir.path());
    cache.setLimit(1'000'000);
    cache.scan();
    const QString path = dir.filePath(QString::fromLatin1(keyOf('a')) + QStringLiteral(".cache"));

    const auto damage = [&](const QByteArray& content) {
        cache.write(keyOf('a'), "image bytes");
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(content);
        file.close();
        REQUIRE_FALSE(cache.read(keyOf('a')).has_value());
        REQUIRE_FALSE(QFile::exists(path));
        REQUIRE(cache.totalBytes() == 0);
    };
    damage("");
    damage("short");
    damage(QByteArray(32, '\0') + "image bytes");

    cache.write(keyOf('a'), "image bytes");
    REQUIRE(QFile::remove(path));  // Someone emptied ~/Library/Caches.
    REQUIRE_FALSE(cache.read(keyOf('a')).has_value());
}

TEST_CASE("disk cache touches only its own files", "[image_cache]") {
    QTemporaryDir dir;
    const auto create = [&](const QString& name) {
        QFile file(dir.filePath(name));
        REQUIRE(file.open(QIODevice::WriteOnly));
        file.write("content");
    };
    const QString leftover = QString::fromLatin1(keyOf('b')) + QStringLiteral(".cache.AbCdEf");
    create(QStringLiteral("holiday.jpg"));
    create(QStringLiteral("notes.cache"));
    create(leftover);
    ImageDiskCache cache(dir.path());
    cache.setLimit(100);
    cache.scan();
    cache.write(keyOf('1'), "bytes");
    cache.clear();
    REQUIRE(cache.totalBytes() == 0);
    REQUIRE(QDir(dir.path()).entryList(QDir::Files, QDir::Name)
            == QStringList{QStringLiteral("holiday.jpg"), QStringLiteral("notes.cache")});
}

TEST_CASE("disk cache stores nothing above its limit", "[image_cache]") {
    QTemporaryDir dir;
    ImageDiskCache cache(dir.path());
    cache.scan();
    cache.write(keyOf('1'), "bytes");
    REQUIRE(cache.totalBytes() == 0);
    cache.setLimit(100);
    cache.write(keyOf('1'), "bytes");
    cache.write(keyOf('2'), QByteArray(200, 'x'));  // Must not push out the small one.
    REQUIRE(cache.read(keyOf('1')) == QByteArray("bytes"));
    cache.setLimit(0);
    REQUIRE(QDir(dir.path()).isEmpty());
}

TEST_CASE("images come from the network once", "[image_cache]") {
    Cached f;
    f.image("/a.png", "picture");
    REQUIRE(f.get("/a.png") == "picture");
    REQUIRE(f.get("/a.png") == "picture");
    REQUIRE(f.http.hits("/a.png") == 1);

    f.restart();
    REQUIRE(f.get("/a.png") == "picture");
    REQUIRE(f.http.hits("/a.png") == 1);
    REQUIRE(f.cache->diskBytes() > 0);
}

TEST_CASE("requests for the same image are merged", "[image_cache]") {
    Cached f;
    f.image("/a.png", "picture");
    Answers answers(*f.cache);
    QUrl withFragment = f.http.url("/a.png");
    withFragment.setFragment(QStringLiteral("x"));
    f.cache->request(f.http.url("/a.png"));
    f.cache->request(f.http.url("/a.png"));
    f.cache->request(withFragment);
    REQUIRE(answers.reach(2));
    test::waitFor([] { return false; }, 100);
    REQUIRE(answers.list.size() == 2);  // One per distinct URL.
    REQUIRE(answers.list.at(1).first == withFragment);
    REQUIRE(f.http.hits("/a.png") == 1);
}

TEST_CASE("image URLs that differ in the query are different images", "[image_cache]") {
    Cached f;
    f.image("/i?w=1", "small");
    f.image("/i?w=2", "large");
    REQUIRE(f.get("/i?w=1") == "small");
    REQUIRE(f.get("/i?w=2") == "large");
}

TEST_CASE("remote images stay off until one is clicked", "[image_cache]") {
    Cached f;
    f.image("/a.png", "picture");
    f.storage.settings().set(QStringLiteral("reading.load_remote_images"), false);
    REQUIRE(f.get("/a.png").isEmpty());
    f.cache->waitForDisk();
    REQUIRE(f.http.requests().isEmpty());
    REQUIRE(f.files().isEmpty());

    REQUIRE(f.get("/a.png", ImageRequest::UserClicked) == "picture");
    REQUIRE(f.http.hits("/a.png") == 1);
}

TEST_CASE("failed and non-image responses are not cached", "[image_cache]") {
    Cached f;
    f.image("/login", "<html>Sign in</html>", "text/html; charset=utf-8");
    f.image("/empty.png", "");
    f.http.route("/big.png", test::ScriptedRoute().streamSize(net::kImageMaxBytes + 1));
    REQUIRE(f.get("/missing.png").isEmpty());
    REQUIRE(f.get("/login").isEmpty());
    REQUIRE(f.get("/empty.png").isEmpty());
    REQUIRE(f.get("/big.png").isEmpty());
    f.cache->waitForDisk();
    REQUIRE(f.files().isEmpty());

    f.image("/missing.png", "back again");
    REQUIRE(f.get("/missing.png") == "back again");
}

TEST_CASE("only web URLs are requested", "[image_cache]") {
    Cached f;
    Answers answers(*f.cache);
    const QStringList urls{QStringLiteral("file:///etc/passwd"), QStringLiteral("data:image/png,x"),
                           QStringLiteral("http://"), QString()};
    for (const QString& url : urls) f.cache->request(QUrl(url));
    REQUIRE(answers.reach(4));
    for (const auto& answer : answers.list) REQUIRE(answer.second.isEmpty());
}

TEST_CASE("dropped requests do not start", "[image_cache]") {
    Cached f;
    for (int i = 0; i < 20; ++i) {
        f.image("/" + QByteArray::number(i), "picture");
        f.cache->request(f.http.url("/" + QByteArray::number(i)));
    }
    Answers answers(*f.cache);
    f.cache->dropWaiting();
    f.image("/next", "next");
    f.cache->request(f.http.url("/next"));
    REQUIRE(answers.reach(7));  // The six that had started, and the new one.
    test::waitFor([] { return false; }, 100);
    REQUIRE(answers.list.size() == 7);
    REQUIRE(f.http.requests().size() == 7);
}

TEST_CASE("clearing and discarding force a new download", "[image_cache]") {
    Cached f;
    f.image("/a.png", "picture");
    f.get("/a.png");
    f.cache->discard(f.http.url("/a.png"));
    f.cache->waitForDisk();
    REQUIRE(f.files().isEmpty());
    f.get("/a.png");
    REQUIRE(f.http.hits("/a.png") == 2);

    QSignalSpy resized(f.cache.get(), &ImageCache::diskBytesChanged);
    f.cache->waitForDisk();
    f.cache->clear();
    REQUIRE(test::waitFor([&] { return f.cache->diskBytes() == 0 && !resized.isEmpty(); }));
    REQUIRE(f.files().isEmpty());
    f.get("/a.png");
    REQUIRE(f.http.hits("/a.png") == 3);
}

TEST_CASE("lowering the limit setting evicts at once", "[image_cache]") {
    Cached f;
    f.image("/a.png", QByteArray(700 * 1024, 'a'));
    f.image("/b.png", QByteArray(700 * 1024, 'b'));
    f.get("/a.png");
    f.get("/b.png");
    f.cache->waitForDisk();
    REQUIRE(f.files().size() == 2);
    f.storage.settings().set(QStringLiteral("cache.image_max_mb"), 1);
    f.cache->waitForDisk();
    REQUIRE(f.files().size() == 1);
}

TEST_CASE("the cache can be destroyed while images load", "[image_cache]") {
    Cached f;
    f.http.route("/slow", test::ScriptedRoute().hangForever());
    f.cache->request(f.http.url("/slow"));
    REQUIRE(test::waitFor([&] { return f.http.hits("/slow") == 1; }));
    f.cache.reset();
}
