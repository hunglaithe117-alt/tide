// The Mastodon source adapter against a local instance.
#include <catch2/catch_test_macros.hpp>

#include "integration/area_helpers.h"
#include "net/http_fetcher.h"
#include "services/sources/source_adapters.h"
#include "services/sources/source_parser.h"

namespace tide {
namespace {

using services::MastodonAdapter;
using services::SourceResolveStatus;
using test::finished;

// Mastodon's RSS has no <title> on its items.
const QByteArray kFeed = R"(<?xml version="1.0"?>
<rss version="2.0" xmlns:media="http://search.yahoo.com/mrss/"><channel>
<title>Alice</title><description>Public posts</description>
<link>https://social.example/@alice</link>
<item><guid isPermaLink="true">https://social.example/@alice/2</guid>
<link>https://social.example/@alice/2</link><pubDate>Tue, 02 Jun 2026 10:00:00 +0000</pubDate>
<description>&lt;p&gt;Hello &lt;a href="https://social.example/tags/qt"&gt;#qt&lt;/a&gt; &amp;amp; friends&lt;/p&gt;</description></item>
<item><guid isPermaLink="true">https://social.example/@alice/1</guid>
<link>https://social.example/@alice/1</link><pubDate>Mon, 01 Jun 2026 10:00:00 +0000</pubDate>
<media:content url="https://social.example/a.jpg" type="image/jpeg" fileSize="10" medium="image"/>
</item></channel></rss>)";

struct Instance {
    test::LocalHttpFixture http;
    net::HttpFetcher fetcher{test::fixtureOptions()};
    services::SourceOptions options;
    std::unique_ptr<MastodonAdapter> adapter;

    Instance() {
        options.mastodonOriginForTests = http.url("/");
        adapter = std::make_unique<MastodonAdapter>(fetcher, options);
    }
    services::SourceResolveResult resolve(const QString& account) {
        return finished(adapter->resolve({{QStringLiteral("account"), account}}));
    }
};

void expectAccount(const char* input, const char* user, const char* instance) {
    INFO(input);
    const auto account = MastodonAdapter::parseAccount(QString::fromLatin1(input));
    REQUIRE(account);
    CHECK(account->user == QString::fromLatin1(user));
    CHECK(account->instance == QString::fromLatin1(instance));
}

}  // namespace

TEST_CASE("Mastodon accounts are read from handles and profile addresses", "[adapter_mastodon]") {
    expectAccount("@alice@Mastodon.Social", "alice", "mastodon.social");
    expectAccount("  alice@social.example  ", "alice", "social.example");
    expectAccount("https://social.example/@alice", "alice", "social.example");
    expectAccount("social.example/@alice/", "alice", "social.example");
    expectAccount("https://social.example/@alice.rss", "alice", "social.example");
    // Somebody else's account seen through your own server lives on theirs.
    expectAccount("https://home.example/@bob@other.example", "bob", "other.example");

    for (const char* input : {"", "alice", "@alice", "https://social.example/", "@@social.example",
                              "https://social.example/@alice/1099", "https://social.example/@",
                              "https://home.example/@bob@", "https://example.com/feed.xml"}) {
        INFO(input);
        CHECK_FALSE(MastodonAdapter::parseAccount(QString::fromLatin1(input)));
    }
}

TEST_CASE("Sites that only look like Mastodon are left to feed discovery", "[adapter_mastodon]") {
    Instance instance;
    CHECK(instance.adapter->valuesFromInput(QStringLiteral("https://social.example/@alice")));
    for (const char* input : {"https://medium.com/@alice", "https://www.tiktok.com/@alice",
                              "https://www.threads.net/@alice", "https://substack.com/@alice"}) {
        INFO(input);
        CHECK_FALSE(instance.adapter->valuesFromInput(QString::fromLatin1(input)));
    }
}

TEST_CASE("Mastodon resolves a handle to the account's RSS feed", "[adapter_mastodon]") {
    Instance instance;
    instance.http.route("/@alice.rss", test::ScriptedRoute().respond(200, kFeed));

    const auto result = instance.resolve(QStringLiteral("@alice@social.example"));
    REQUIRE(result.status == SourceResolveStatus::Ok);
    CHECK(result.subscription.kind == SourceKind::Mastodon);
    CHECK(result.subscription.url == instance.http.url("/@alice.rss").toString());
    CHECK_FALSE(result.subscription.urlKey.isEmpty());
    CHECK(result.subscription.title == QStringLiteral("Alice"));
    CHECK(result.preview.items.size() == 2);
}

TEST_CASE("Mastodon posts get a title from their text", "[adapter_mastodon]") {
    Feed feed;
    feed.url = QStringLiteral("https://social.example/@alice.rss");
    feed.sourceKind = SourceKind::Mastodon;
    net::FetchResult response;
    response.status = net::FetchStatus::Ok;
    response.contentType = QStringLiteral("application/rss+xml");
    response.body = std::make_shared<const QByteArray>(kFeed);

    const auto parsed = services::parseSource(feed, response, 1'798'000'000);
    REQUIRE(parsed.ok());
    REQUIRE(parsed.feed.items.size() == 2);
    CHECK(parsed.feed.items[0].title == QStringLiteral("Hello #qt & friends"));
    CHECK(parsed.feed.items[1].title == QStringLiteral("Mastodon post"));  // A picture only.
    CHECK(parsed.feed.items[0].guid != parsed.feed.items[1].guid);

    // A long post is cut to a headline.
    QByteArray longFeed = kFeed;
    longFeed.replace("Hello ", QByteArray("word ").repeated(60));
    response.body = std::make_shared<const QByteArray>(longFeed);
    const QString title = services::parseSource(feed, response, 1'798'000'000).feed.items[0].title;
    CHECK(title.size() <= 120);
    CHECK(title.endsWith(QChar(0x2026)));
}

TEST_CASE("Mastodon reports bad input and missing accounts", "[adapter_mastodon]") {
    Instance instance;
    const auto empty = instance.resolve(QString());
    CHECK(empty.status == SourceResolveStatus::InvalidInput);
    CHECK(empty.fieldErrors.size() == 1);
    CHECK(instance.resolve(QStringLiteral("nobody")).status == SourceResolveStatus::InvalidInput);
    CHECK(instance.http.requests().isEmpty());

    const auto missing = instance.resolve(QStringLiteral("@ghost@social.example"));
    CHECK(missing.status == SourceResolveStatus::Failed);
    CHECK_FALSE(missing.error.isEmpty());

    instance.http.route("/@page.rss",
                        test::ScriptedRoute().respond(200, "<html>no</html>", "text/html"));
    const auto notFeed = instance.resolve(QStringLiteral("@page@social.example"));
    CHECK(notFeed.status == SourceResolveStatus::Failed);
    CHECK_FALSE(notFeed.error.isEmpty());
}

TEST_CASE("Mastodon never follows a permanent move of the account feed", "[adapter_mastodon]") {
    Instance instance;
    instance.http.route("/@alice.rss", test::ScriptedRoute().redirect(301, "/moved"));
    instance.http.route("/moved", test::ScriptedRoute().respond(200, kFeed));
    Feed feed;
    feed.url = instance.http.url("/@alice.rss").toString();
    feed.sourceKind = SourceKind::Mastodon;

    const net::FetchResult result =
        test::await(instance.adapter->fetch(feed, instance.http.request("/@alice.rss")));
    CHECK(result.status == net::FetchStatus::Ok);
    CHECK_FALSE(result.permanentRedirect);
}

TEST_CASE("A Mastodon hashtag page is followed through its own feed", "[adapter_mastodon]") {
    Instance instance;
    instance.http.route("/tags/qt.rss", test::ScriptedRoute().respond(200, kFeed));

    const auto result = instance.resolve(QStringLiteral("https://social.example/tags/qt"));

    REQUIRE(result.ok());
    CHECK(result.subscription.url.endsWith(QStringLiteral("/tags/qt.rss")));
    CHECK(result.preview.items.size() == 2);
    // Blogs have tag pages too: a pasted one stays with feed discovery.
    CHECK_FALSE(instance.adapter->valuesFromInput(QStringLiteral("https://blog.example/tags/qt")));
}

}  // namespace tide
