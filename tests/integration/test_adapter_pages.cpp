// Bluesky, Telegram and scraped web pages (T7.3): what each fixture yields, what reaches the
// database, and how a page that stopped matching is reported.
#include <catch2/catch_test_macros.hpp>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>

#include "integration/area_helpers.h"
#include "net/http_fetcher.h"
#include "services/fetch_scheduler.h"
#include "services/ingest_pipeline.h"
#include "services/sources/source_adapters.h"
#include "services/sources/source_parser.h"
#include "services/sources/source_registry.h"

namespace tide {
namespace {

using services::SourceOutcome;
using test::column;
using test::finished;
using test::scalar;

constexpr qint64 kNow = 1'798'000'000;

net::FetchResult answer(const QByteArray& body, const QString& url, const QString& type) {
    net::FetchResult result;
    result.status = net::FetchStatus::Ok;
    result.httpStatus = 200;
    result.finalUrl = QUrl(url);
    result.contentType = type;
    result.body = std::make_shared<const QByteArray>(body);
    result.bytesRead = body.size();
    return result;
}

services::ParsedSource parse(SourceKind kind, const QByteArray& body, const QString& url,
                             const QString& type, const QString& config = {}) {
    Feed feed;
    feed.url = url;
    feed.sourceKind = kind;
    feed.sourceConfigJson = config;
    return services::parseSource(feed, answer(body, url, type), kNow);
}

// Stores `body` as one poll of a new feed of this kind.
void ingest(test::StorageFixture& storage, SourceKind kind, const QByteArray& body,
            const QString& url, const QString& type) {
    Feed feed = test::feedNamed(QStringLiteral("s%1").arg(static_cast<int>(kind)));
    feed.url = url;
    feed.sourceKind = kind;
    const qint64 id = storage.addFeed(feed);
    services::IngestJob job;
    job.feed = storage.feed(id);
    job.response = answer(body, url, type);
    job.startedAt = kNow - 1;
    job.finishedAt = kNow;
    services::IngestPipeline pipeline(storage.engine(), nullptr);
    REQUIRE(finished(pipeline.ingest(job)).ok);
}

const QString kFirstText = QStringLiteral("Tom & Jerry <script>alert(1)</script>\nSee example.com/a...");

QByteArray blueskyFeed() {
    const auto post = [](const QString& key, const QString& text) {
        return QJsonObject{
            {QStringLiteral("uri"),
             QStringLiteral("at://did:plc:abc/app.bsky.feed.post/") + key},
            {QStringLiteral("indexedAt"), QStringLiteral("2026-12-20T10:00:05Z")},
            {QStringLiteral("author"),
             QJsonObject{{QStringLiteral("handle"), QStringLiteral("alice.bsky.social")},
                         {QStringLiteral("displayName"), QStringLiteral("Alice")}}},
            {QStringLiteral("record"),
             QJsonObject{{QStringLiteral("text"), text},
                         {QStringLiteral("createdAt"), QStringLiteral("2001-01-01T00:00:00Z")}}}};
    };
    QJsonObject first = post(QStringLiteral("3aaa"), kFirstText);
    const QByteArray utf8 = kFirstText.toUtf8();
    const qsizetype start = utf8.indexOf("example.com/a...");
    QJsonObject record = first.value(QStringLiteral("record")).toObject();
    record.insert(
        QStringLiteral("facets"),
        QJsonArray{QJsonObject{
            {QStringLiteral("index"),
             QJsonObject{{QStringLiteral("byteStart"), start},
                         {QStringLiteral("byteEnd"), start + 16}}},
            {QStringLiteral("features"),
             QJsonArray{QJsonObject{
                 {QStringLiteral("uri"), QStringLiteral("https://example.com/a/long/path")}}}}}});
    first.insert(QStringLiteral("record"), record);
    QJsonObject third = post(QStringLiteral("3ccc"), QStringLiteral("A picture"));
    third.insert(
        QStringLiteral("embed"),
        QJsonObject{{QStringLiteral("images"),
                     QJsonArray{QJsonObject{
                         {QStringLiteral("fullsize"),
                          QStringLiteral("https://cdn.example.com/full.jpg")},
                         {QStringLiteral("alt"), QStringLiteral("A cat")}}}}});
    return QJsonDocument(
               QJsonObject{
                   {QStringLiteral("feed"),
                    QJsonArray{
                        QJsonObject{{QStringLiteral("post"), first}},
                        QJsonObject{{QStringLiteral("post"),
                                     post(QStringLiteral("3bbb"), QStringLiteral("Second"))}},
                        QJsonObject{{QStringLiteral("post"), third}}}}})
        .toJson();
}

const QString kBlueskyUrl =
    QStringLiteral("https://public.api.bsky.app/xrpc/app.bsky.feed.getAuthorFeed?actor=x");

QByteArray telegramMessage(int number) {
    const QByteArray n = QByteArray::number(number);
    return "<div class=\"tgme_widget_message\" data-post=\"tide/" + n +
           "\"><a class=\"tgme_widget_message_photo_wrap\" style=\"width:800px;"
           "background-image:url('https://cdn.example.com/photo" + n + ".jpg')\"></a>"
           "<div class=\"tgme_widget_message_text\">Message " + n +
           "<br><b onclick=\"x()\">bold</b><script>bad()</script></div>"
           "<a class=\"tgme_widget_message_date\" href=\"https://t.me/tide/" + n +
           "\"><time datetime=\"2026-12-20T1" + n + ":00:00+00:00\"></time></a></div>";
}

QByteArray telegramPage(const QByteArray& messages) {
    return "<html><body><div class=\"tgme_channel_info_header_title\">Tide</div>" + messages +
           "</body></html>";
}

QByteArray blogPage(const QByteArray& cardClass) {
    QByteArray html = "<html><head><title>Blog</title></head><body>";
    for (int i = 1; i <= 5; ++i) {
        const QByteArray n = QByteArray::number(i);
        html += "<article class=\"" + cardClass + "\"><h2><a href=\"/posts/" + n + "\">Post " + n +
                "</a></h2><time datetime=\"2026-12-1" + n + "T08:00:00Z\">d</time><p>Summary " +
                n + "</p></article>";
    }
    return html + "</body></html>";
}

const QString kSelectors = QStringLiteral(
    R"({"item":"article.post","title":"h2","link":"a","summary":"p","date":"time"})");

}  // namespace

TEST_CASE("Bluesky posts keep their at:// ids and are stored sanitized and escaped once",
          "[adapter_bluesky]") {
    const auto first = parse(SourceKind::Bluesky, blueskyFeed(), kBlueskyUrl,
                             QStringLiteral("application/json"));
    const auto second = parse(SourceKind::Bluesky, blueskyFeed(), kBlueskyUrl,
                              QStringLiteral("application/json"));
    REQUIRE(first.ok());
    REQUIRE(first.feed.items.size() == 3);
    for (qsizetype i = 0; i < 3; ++i) {
        CHECK(first.feed.items[i].guid.startsWith(
            QStringLiteral("at://did:plc:abc/app.bsky.feed.post/3")));
        CHECK(second.feed.items[i].guid == first.feed.items[i].guid);
    }
    // The server's time, not the one the author's app wrote.
    CHECK(first.feed.items[0].publishedAt
          == QDateTime::fromString(QStringLiteral("2026-12-20T10:00:05Z"), Qt::ISODate)
                 .toSecsSinceEpoch());
    REQUIRE(first.feed.items[2].enclosures.size() == 1);
    CHECK(first.feed.items[2].enclosures[0].url.toString()
          == QStringLiteral("https://cdn.example.com/full.jpg"));
    CHECK(first.feed.items[2].enclosures[0].mime.startsWith(QStringLiteral("image/")));

    test::StorageFixture storage;
    ingest(storage, SourceKind::Bluesky, blueskyFeed(), kBlueskyUrl,
           QStringLiteral("application/json"));
    CHECK(scalar(storage, QStringLiteral("SELECT COUNT(*) FROM article")) == QStringLiteral("3"));
    const QString where = QStringLiteral(" FROM article WHERE guid LIKE '%3aaa'");
    const QString html = scalar(storage, QStringLiteral("SELECT content_html") + where);
    const QString text = scalar(storage, QStringLiteral("SELECT content_text") + where);
    INFO(html.toStdString());
    CHECK_FALSE(html.contains(QStringLiteral("<script")));
    CHECK_FALSE(html.contains(QStringLiteral("&amp;amp;")));
    CHECK(text.contains(QStringLiteral("Tom & Jerry <script>alert(1)</script>")));
    CHECK(html.contains(QStringLiteral("href=\"https://example.com/a/long/path\"")));
    CHECK(html.contains(QStringLiteral(">example.com/a...</a>")));
    CHECK(scalar(storage, QStringLiteral("SELECT url FROM enclosure"))
          == QStringLiteral("https://cdn.example.com/full.jpg"));
}

TEST_CASE("A Bluesky handle is resolved to its DID", "[adapter_bluesky]") {
    test::LocalHttpFixture http;
    http.route("/xrpc/com.atproto.identity.resolveHandle?handle=alice.bsky.social",
               test::ScriptedRoute().respond(200, R"({"did":"did:plc:abc"})", "application/json"));
    http.route("/xrpc/app.bsky.feed.getAuthorFeed?actor=did:plc:abc&limit=30",
               test::ScriptedRoute().respond(200, blueskyFeed(), "application/json"));
    net::HttpFetcher fetcher(test::fixtureOptions());
    services::SourceOptions options;
    options.bluesky = http.url("");
    services::BlueskyAdapter adapter(fetcher, options);
    const auto resolve = [&](const QString& input) {
        return finished(adapter.resolve({{QStringLiteral("account"), input}}));
    };

    const auto result = resolve(QStringLiteral("@alice.bsky.social"));
    INFO(result.error.toStdString());
    REQUIRE(result.ok());
    CHECK(result.subscription.configJson == QStringLiteral(R"({"did":"did:plc:abc"})"));
    CHECK(result.subscription.url.contains(QStringLiteral("actor=did:plc:abc")));
    CHECK(result.subscription.title == QStringLiteral("Alice"));
    CHECK(result.preview.items.size() == 3);

    const auto unknown = resolve(QStringLiteral("@nobody.bsky.social"));
    CHECK_FALSE(unknown.ok());
    CHECK_FALSE(unknown.error.isEmpty());
}

TEST_CASE("Telegram messages carry their pictures and are sanitized by ingest",
          "[adapter_telegram]") {
    const QByteArray page =
        telegramPage(telegramMessage(1) + telegramMessage(2) + telegramMessage(3));
    const QString url = QStringLiteral("https://t.me/s/tide");
    const auto parsed =
        parse(SourceKind::Telegram, page, url, QStringLiteral("text/html; charset=utf-8"));
    REQUIRE(parsed.ok());
    REQUIRE(parsed.feed.items.size() == 3);
    for (const ParsedItem& item : parsed.feed.items) {
        REQUIRE(item.enclosures.size() == 1);
        CHECK(item.enclosures[0].mime.startsWith(QStringLiteral("image/")));
        CHECK(item.enclosures[0].url.toString().startsWith(
            QStringLiteral("https://cdn.example.com/photo")));
        CHECK(item.html.contains(QStringLiteral("bad()")));  // The adapter does not sanitize.
    }
    CHECK(parsed.feed.items[0].guid == QStringLiteral("tg-tide-3"));

    test::StorageFixture storage;
    ingest(storage, SourceKind::Telegram, page, url, QStringLiteral("text/html; charset=utf-8"));
    const QStringList bodies = column(storage, QStringLiteral("SELECT content_html FROM article"));
    REQUIRE(bodies.size() == 3);
    for (const QString& html : bodies) {
        CHECK_FALSE(html.contains(QStringLiteral("onclick")));
        CHECK_FALSE(html.contains(QStringLiteral("bad()")));
        CHECK(html.contains(QStringLiteral("<img")));
    }
    CHECK(scalar(storage, QStringLiteral("SELECT COUNT(*) FROM enclosure"))
          == QStringLiteral("3"));
}

TEST_CASE("A private Telegram channel is a format problem, an empty one is not",
          "[adapter_telegram]") {
    const QString url = QStringLiteral("https://t.me/s/secret");
    // What t.me answers for a channel without a public preview.
    const auto hidden = parse(
        SourceKind::Telegram,
        "<html><body><div class=\"tgme_page\"><div class=\"tgme_page_title\">Secret</div>"
        "<a class=\"tgme_action_button_new\">View in Telegram</a></div></body></html>",
        url, QStringLiteral("text/html"));
    CHECK(hidden.outcome == SourceOutcome::FormatChanged);
    CHECK(hidden.error.contains(QStringLiteral("private")));

    const auto empty = parse(SourceKind::Telegram, telegramPage({}), url,
                             QStringLiteral("text/html"));
    CHECK(empty.ok());
    CHECK(empty.feed.items.isEmpty());
    CHECK(services::minPollMinutes(SourceKind::Telegram) >= 15);
    CHECK(services::minPollMinutes(SourceKind::Bluesky) >= 15);
    CHECK(services::minPollMinutes(SourceKind::HtmlScrape) >= 15);
}

TEST_CASE("The documented selectors give five rows with absolute links", "[adapter_scrape]") {
    const auto parsed = parse(SourceKind::HtmlScrape, blogPage("post"),
                              QStringLiteral("https://blog.example/news/"),
                              QStringLiteral("text/html"), kSelectors);
    REQUIRE(parsed.ok());
    REQUIRE(parsed.feed.items.size() == 5);
    for (int i = 0; i < 5; ++i) {
        const ParsedItem& item = parsed.feed.items[i];
        CHECK(item.title == QStringLiteral("Post %1").arg(i + 1));
        CHECK(item.url.toString() == QStringLiteral("https://blog.example/posts/%1").arg(i + 1));
    }
}

TEST_CASE("A page that stops matching is reported and the feed stays enabled",
          "[adapter_scrape]") {
    test::LocalHttpFixture http;
    http.route("/news", test::ScriptedRoute().respond(200, blogPage("post"), "text/html"));
    test::StorageFixture storage;
    net::HttpFetcher fetcher(test::fixtureOptions());
    test::NoKeychain keychain;
    services::SourceRegistry sources(fetcher, &keychain);
    services::IngestPipeline pipeline(storage.engine(), nullptr);
    services::SchedulerOptions options;
    options.transport = sources.transport();
    services::FetchScheduler scheduler(storage.engine(), fetcher, storage.settings(), pipeline,
                                       nullptr, std::move(options));

    Feed feed = test::feedNamed(QStringLiteral("scraped"));
    feed.url = http.url("/news").toString();
    feed.sourceKind = SourceKind::HtmlScrape;
    feed.sourceConfigJson = kSelectors;
    const qint64 id = storage.addFeed(feed);

    QSignalSpy done(&scheduler, &services::FetchScheduler::feedFinished);
    const auto poll = [&] {
        const qsizetype before = done.size();
        scheduler.refresh({id});
        REQUIRE(test::waitFor([&] { return done.size() > before; }, 10'000 * test::kTimeScale));
    };
    poll();
    CHECK(storage.feed(id).lastError.isEmpty());
    CHECK(storage.feed(id).lastSuccessAt > 0);
    CHECK(scalar(storage, QStringLiteral("SELECT COUNT(*) FROM article")) == QStringLiteral("5"));

    http.route("/news", test::ScriptedRoute().respond(200, blogPage("redesigned"), "text/html"));
    poll();
    const Feed broken = storage.feed(id);
    CHECK(broken.lastError.contains(QStringLiteral("layout may have changed")));
    CHECK(broken.errorCount == 1);
    CHECK_FALSE(broken.disabled);
    CHECK(scalar(storage, QStringLiteral("SELECT COUNT(*) FROM article")) == QStringLiteral("5"));
}

}  // namespace tide
