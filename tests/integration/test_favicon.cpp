#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>

#include "core/discovery_links.h"
#include "net/http_fetcher.h"
#include "services/favicon_service.h"
#include "services/icon_decoder.h"
#include "support/local_http_fixture.h"
#include "support/storage_fixture.h"

using namespace tide;
using namespace tide::services;
using namespace tide::test;

namespace {

// Accepts bytes that start with "IMG".
class StubDecoder : public IIconDecoder {
public:
    QByteArray toIconPng(const QByteArray& bytes) const override {
        return bytes.startsWith("IMG") ? "PNG:" + bytes : QByteArray();
    }
};

struct Harness {
    Harness() {
        service.setClock([this] { return now; });
    }
    Feed add(const QByteArray& iconPath) {
        Feed feed;
        feed.url = server.url("/feed").toString();
        feed.siteUrl = server.url("/site").toString();
        if (!iconPath.isEmpty()) feed.iconUrl = server.url(iconPath).toString();
        return store.feed(store.addFeed(feed));
    }
    bool refresh(const Feed& feed) {
        QSignalSpy finished(&service, &FaviconService::finished);
        service.refreshIfDue(feed);
        REQUIRE(waitFor([&] { return finished.size() == 1; }, 20'000));
        return finished.first().at(1).toBool();
    }

    qint64 now = 1'800'000'000;
    LocalHttpFixture server;
    StorageFixture store;
    net::HttpFetcher fetcher{fixtureOptions()};
    core::DiscoveryLinkExtractor links;
    StubDecoder decoder;
    FaviconService service{store.engine(), fetcher, links, decoder};
};

}  // namespace

TEST_CASE("the icon a feed declares is stored with its validator", "[favicon]") {
    Harness h;
    h.server.route("/icon", ScriptedRoute().respond(200, "IMG1", "image/png").conditional("\"i\""));
    Feed feed = h.add("/icon");
    CHECK(h.refresh(feed));
    feed = h.store.feed(feed.id);
    CHECK(feed.iconBlob == "PNG:IMG1");
    CHECK(feed.iconEtag == QStringLiteral("\"i\""));
    CHECK(feed.iconFetchedAt == h.now);
    CHECK_FALSE(FaviconService::isDue(feed, h.now + 13 * 86400));

    // Two weeks later the server answers 304: the icon stays and the check date moves.
    h.now += 15 * 86400;
    CHECK_FALSE(h.refresh(feed));
    feed = h.store.feed(feed.id);
    CHECK(feed.iconBlob == "PNG:IMG1");
    CHECK(feed.iconFetchedAt == h.now);
}

TEST_CASE("the site's link is used when the feed's icon is unusable", "[favicon]") {
    Harness h;
    h.server.route("/broken", ScriptedRoute().respond(200, "not an image", "image/png"));
    h.server.route("/site", ScriptedRoute().respond(
            200, "<html><head><link rel=\"icon\" href=\"/i.png\"></head></html>", "text/html"));
    h.server.route("/i.png", ScriptedRoute().respond(200, "IMG2", "image/png"));
    const Feed feed = h.add("/broken");
    CHECK(h.refresh(feed));
    CHECK(h.store.feed(feed.id).iconBlob == "PNG:IMG2");
}

TEST_CASE("an oversize icon is skipped and the feed is not blamed", "[favicon]") {
    Harness h;
    h.server.route("/huge", ScriptedRoute().streamSize(300 * 1024));
    const Feed feed = h.add("/huge");
    CHECK_FALSE(h.refresh(feed));
    const Feed after = h.store.feed(feed.id);
    CHECK(h.server.hits("/favicon.ico") == 1);
    CHECK(after.errorCount == 0);
    CHECK(after.iconBlob.isEmpty());
    // Not retried on every poll.
    CHECK_FALSE(FaviconService::isDue(after, h.now + 3600));
    CHECK(FaviconService::isDue(after, h.now + 2 * 86400));
}

TEST_CASE("destroying FaviconService waits for in-flight decoding before returning", "[favicon]") {
    struct BlockingDecoder : IIconDecoder {
        std::promise<void> entered;
        std::atomic<bool> finished{false};
        std::atomic<bool> touchedAfterDestroy{false};
        std::atomic<bool> serviceDestroyed{false};

        QByteArray toIconPng(const QByteArray& bytes) const override {
            const_cast<std::promise<void>&>(entered).set_value();
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
            if (serviceDestroyed.load()) {
                const_cast<std::atomic<bool>&>(touchedAfterDestroy).store(true);
            }
            const_cast<std::atomic<bool>&>(finished).store(true);
            return bytes.startsWith("IMG") ? "PNG:" + bytes : QByteArray();
        }
    };

    LocalHttpFixture server;
    server.route("/slow-icon", ScriptedRoute().respond(200, "IMG-SLOW", "image/png"));
    StorageFixture store;
    net::HttpFetcher fetcher{fixtureOptions()};
    core::DiscoveryLinkExtractor links;
    BlockingDecoder decoder;
    auto enteredFuture = decoder.entered.get_future();

    Feed feed;
    feed.url = server.url("/feed").toString();
    feed.siteUrl = server.url("/site").toString();
    feed.iconUrl = server.url("/slow-icon").toString();
    feed = store.feed(store.addFeed(feed));

    auto service = std::make_unique<FaviconService>(store.engine(), fetcher, links, decoder);
    service->setClock([] { return 1'800'000'000; });
    service->refreshIfDue(feed);

    REQUIRE(waitFor([&] {
        return enteredFuture.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready;
    }, 20'000));

    service.reset();
    decoder.serviceDestroyed.store(true);

    CHECK(decoder.finished.load());
    CHECK_FALSE(decoder.touchedAfterDestroy.load());
}
