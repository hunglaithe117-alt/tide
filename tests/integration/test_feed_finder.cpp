#include <catch2/catch_test_macros.hpp>

#include <QSet>

#include "core/discovery_links.h"
#include "net/http_fetcher.h"
#include "services/feed_finder.h"
#include "support/local_http_fixture.h"

using namespace tide;
using namespace tide::services;
using namespace tide::test;

namespace {

QByteArray rss(const QByteArray& title) {
    return "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>" + title
           + "</title><link>https://example.com/</link><description>d</description>"
             "<item><title>One</title><guid>1</guid></item></channel></rss>";
}

ScriptedRoute html(const QByteArray& head) {
    return ScriptedRoute().respond(
            200, "<!doctype html><html><head>" + head + "</head><body>Hello</body></html>",
            "text/html");
}

struct Harness {
    DiscoveryResult find(const QString& input) {
        QFuture<DiscoveryResult> future = finder.find(input);
        REQUIRE(waitFor([&] { return future.isFinished(); }, 20'000));
        return future.result();
    }
    DiscoveryResult findPath(const QByteArray& path) { return find(server.url(path).toString()); }

    LocalHttpFixture server;
    net::HttpFetcher fetcher{fixtureOptions()};
    core::DiscoveryLinkExtractor links;
    FeedFinder finder{fetcher, links};
};

}  // namespace

TEST_CASE("typed addresses are normalized", "[feed_finder]") {
    const auto url = [](const char* text) {
        return FeedFinder::urlFromInput(QString::fromLatin1(text)).toString();
    };
    CHECK(url(" example.com/blog ") == QStringLiteral("https://example.com/blog"));
    CHECK(url("feed://example.com/rss") == QStringLiteral("https://example.com/rss"));
    CHECK(url("feed:http://example.com/rss") == QStringLiteral("http://example.com/rss"));
    CHECK(url("news").isEmpty());
    CHECK(url("").isEmpty());
    CHECK(url("file:///etc/passwd").isEmpty());
    CHECK(url("javascript:alert(1)").isEmpty());
}

TEST_CASE("a feed address is returned as it is", "[feed_finder]") {
    Harness h;
    h.server.route("/feed.xml", ScriptedRoute().respond(200, rss("Direct")));
    const DiscoveryResult result = h.findPath("/feed.xml");
    REQUIRE(result.feeds.size() == 1);
    CHECK(result.feeds[0].title == QStringLiteral("Direct"));
    CHECK(result.feeds[0].format == QStringLiteral("rss2"));
    CHECK(result.feeds[0].itemCount == 1);
    CHECK(result.error.isEmpty());
    CHECK(h.server.requests().size() == 1);
}

TEST_CASE("page links are resolved, validated and deduplicated", "[feed_finder]") {
    Harness h;
    h.server.route("/", html("<base href=\"/blog/\">"
                             "<link rel=\"alternate\" type=\"application/rss+xml\" href=\"a.xml\">"
                             "<link rel=\"alternate\" type=\"application/atom+xml\" href=\"/b.xml\">"
                             "<link rel=\"alternate\" type=\"application/rss+xml\" href=\"/moved\">"
                             "<link rel=\"alternate\" type=\"application/rss+xml\" href=\"/dead\">"));
    h.server.route("/blog/a.xml", ScriptedRoute().respond(200, rss("A")));
    h.server.route("/b.xml", ScriptedRoute().respond(200, rss("B")));
    h.server.route("/moved", ScriptedRoute().redirect(301, "/b.xml"));
    const DiscoveryResult result = h.findPath("/");
    REQUIRE(result.feeds.size() == 2);
    CHECK(result.feeds[0].url == h.server.url("/blog/a.xml"));
    CHECK(result.feeds[1].url == h.server.url("/b.xml"));
}

TEST_CASE("well-known paths are tried last", "[feed_finder]") {
    Harness h;
    h.server.route("/page", html(""));
    h.server.route("/atom.xml", ScriptedRoute().respond(200, rss("Hidden")));
    const DiscoveryResult result = h.findPath("/page");
    REQUIRE(result.feeds.size() == 1);
    CHECK(result.feeds[0].url == h.server.url("/atom.xml"));
}

TEST_CASE("a page whose only link is not a feed gives an error", "[feed_finder]") {
    Harness h;
    h.server.route("/", html("<link rel=\"alternate\" type=\"application/rss+xml\" href=\"/x\">"));
    h.server.route("/x", html(""));
    const DiscoveryResult result = h.findPath("/");
    CHECK(result.feeds.isEmpty());
    CHECK_FALSE(result.error.isEmpty());
    // The page, its link and six guesses: a failed search stays polite.
    CHECK(h.server.requests().size() == 8);
}

TEST_CASE("an adapter's candidates come before the page", "[feed_finder]") {
    Harness h;
    h.server.route("/channel-feed", ScriptedRoute().respond(200, rss("Channel")));
    h.finder.addHook([&](const QUrl& url) {
        return url.path() == QLatin1String("/channel") ? QVector<QUrl>{h.server.url("/channel-feed")}
                                                       : QVector<QUrl>{};
    });
    const DiscoveryResult result = h.findPath("/channel");
    REQUIRE(result.feeds.size() == 1);
    CHECK(h.server.hits("/channel") == 0);
}

TEST_CASE("a page over 2 MB is refused", "[feed_finder]") {
    Harness h;
    h.server.route("/big", ScriptedRoute().streamSize(3 * 1024 * 1024));
    CHECK(h.findPath("/big").feeds.isEmpty());
}

TEST_CASE("a new search and cancel() both end the running one", "[feed_finder]") {
    Harness h;
    h.server.route("/hang", ScriptedRoute().hangForever());
    h.server.route("/feed.xml", ScriptedRoute().respond(200, rss("Direct")));
    QFuture<DiscoveryResult> first = h.finder.find(h.server.url("/hang").toString());
    CHECK(h.findPath("/feed.xml").feeds.size() == 1);
    REQUIRE(first.isFinished());
    CHECK(first.result().canceled);

    QFuture<DiscoveryResult> second = h.finder.find(h.server.url("/hang").toString());
    h.finder.cancel();
    CHECK(second.result().canceled);
    CHECK(waitFor([&] { return h.fetcher.snapshot().activeInteractive == 0; }));
}
