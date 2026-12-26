#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimeZone>
#include <QUrl>

#include "core/ics_parser.h"
#include "core/scrape_rules.h"
#include "net/http_fetcher.h"
#include "services/csv_export.h"
#include "services/sources/source_adapters.h"
#include "services/sources/source_parser.h"
#include "services/sources/source_registry.h"

namespace tide {
namespace {

net::FetchResult makeResponse(const QByteArray& body, const QString& contentType,
                              const QString& url = QStringLiteral("https://example.com/feed")) {
    net::FetchResult r;
    r.status = net::FetchStatus::Ok;
    r.httpStatus = 200;
    r.finalUrl = QUrl(url);
    r.contentType = contentType;
    r.body = std::make_shared<const QByteArray>(body);
    return r;
}

}  // namespace

TEST_CASE("IcsParser parses single and recurring events and parseFeedDocument auto-detects",
          "[sources_and_formats]") {
    const qint64 now = QDateTime(QDate(2026, 12, 20), QTime(12, 0), QTimeZone::utc()).toSecsSinceEpoch();
    const QByteArray ics =
        "BEGIN:VCALENDAR\r\n"
        "VERSION:2.0\r\n"
        "X-WR-CALNAME:Team Events\r\n"
        "BEGIN:VEVENT\r\n"
        "UID:evt-1@example.com\r\n"
        "DTSTART:20261221T100000Z\r\n"
        "DTEND:20261221T110000Z\r\n"
        "SUMMARY:Release Review\r\n"
        "DESCRIPTION:Ship Tide 0.1\r\n"
        "URL:https://example.com/events/1\r\n"
        "END:VEVENT\r\n"
        "BEGIN:VEVENT\r\n"
        "UID:evt-rec@example.com\r\n"
        "DTSTART:20261222T090000Z\r\n"
        "RRULE:FREQ=DAILY;COUNT=3\r\n"
        "SUMMARY:Daily Standup\r\n"
        "END:VEVENT\r\n"
        "END:VCALENDAR\r\n";

    REQUIRE(core::looksLikeCalendar(ics));

    HttpMeta meta;
    meta.finalUrl = QUrl(QStringLiteral("https://example.com/cal.ics"));
    meta.contentType = QStringLiteral("text/calendar");
    meta.fetchedAt = now;

    const ParseResult parsed = core::parseFeedDocument(ics, meta);
    REQUIRE(parsed.ok);
    CHECK(parsed.format == QStringLiteral("ics"));
    CHECK(parsed.feed.title == QStringLiteral("Team Events"));
    REQUIRE(parsed.feed.items.size() == 4);
}

TEST_CASE("ScrapeRules extracts articles and flags broken layouts or invalid selectors",
          "[sources_and_formats]") {
    const QByteArray html = R"(
      <!doctype html><html><head><title>Dev Blog</title></head><body>
        <article class="post">
          <h2><a href="/posts/first">First Post</a></h2>
          <time datetime="2026-12-20T08:00:00Z">Dec 20, 2026</time>
          <p>Hello world summary.</p>
        </article>
        <article class="post">
          <h2><a href="/posts/second">Second Post</a></h2>
          <p>Another summary.</p>
        </article>
      </body></html>
    )";

    Feed feed;
    feed.url = QStringLiteral("https://blog.example.com/");
    feed.sourceKind = SourceKind::HtmlScrape;
    feed.sourceConfigJson = QStringLiteral(R"({"item":"article.post","title":"h2","link":"a"})");

    const qint64 now = 1'798'000'000;
    const auto parsed = services::parseSource(
        feed, makeResponse(html, QStringLiteral("text/html"), feed.url), now);
    REQUIRE(parsed.ok());
    CHECK(parsed.format == QStringLiteral("html_scrape"));
    REQUIRE(parsed.feed.items.size() == 2);
    CHECK(parsed.feed.ttlMinutes.value_or(0) >= 15);

    feed.sourceConfigJson = QStringLiteral(R"({"item":".missing-selector"})");
    const auto broken = services::parseSource(
        feed, makeResponse(html, QStringLiteral("text/html"), feed.url), now);
    CHECK(broken.outcome == services::SourceOutcome::FormatChanged);

    feed.sourceConfigJson = QStringLiteral(R"({"item":"div[[["})");
    const auto invalid = services::parseSource(
        feed, makeResponse(html, QStringLiteral("text/html"), feed.url), now);
    CHECK(invalid.outcome == services::SourceOutcome::Unusable);
}

TEST_CASE("SourceParser handles Bluesky JSON, Telegram HTML, IMAP batches and poll floors",
          "[sources_and_formats]") {
    const qint64 now = 1'798'000'000;

    SECTION("Bluesky JSON API") {
        const QByteArray json = R"({
          "feed": [{
            "post": {
              "uri": "at://did:plc:abc/app.bsky.feed.post/3kxyz",
              "author": {"handle": "alice.bsky.social", "displayName": "Alice"},
              "record": {"text": "Hello from Bluesky!\nSecond line.", "createdAt": "2026-12-20T10:00:00Z"}
            }
          }]
        })";
        Feed feed;
        feed.url = QStringLiteral("https://public.api.bsky.app/xrpc/app.bsky.feed.getAuthorFeed?actor=alice.bsky.social");
        feed.sourceKind = SourceKind::Bluesky;
        const auto parsed = services::parseSource(
            feed, makeResponse(json, QStringLiteral("application/json"), feed.url), now);
        REQUIRE(parsed.ok());
        CHECK(parsed.format == QStringLiteral("bluesky"));
        CHECK(parsed.feed.title == QStringLiteral("Alice"));
        REQUIRE(parsed.feed.items.size() == 1);
        CHECK(parsed.feed.items[0].guid == QStringLiteral("at://did:plc:abc/app.bsky.feed.post/3kxyz"));
        CHECK(parsed.feed.items[0].url.toString()
              == QStringLiteral("https://bsky.app/profile/alice.bsky.social/post/3kxyz"));
    }

    SECTION("Telegram public channel HTML and FormatChanged") {
        const QByteArray tgHtml = R"(
          <html><body>
            <div class="tgme_channel_info_header_title">Tide News</div>
            <div class="tgme_widget_message" data-post="tidenews/42">
              <div class="tgme_widget_message_text">Launch day!<br>Everything works.</div>
              <a class="tgme_widget_message_date" href="/tidenews/42">
                <time datetime="2026-12-20T12:00:00+00:00"></time>
              </a>
            </div>
          </body></html>
        )";
        Feed feed;
        feed.url = QStringLiteral("https://t.me/s/tidenews");
        feed.sourceKind = SourceKind::Telegram;
        const auto parsed = services::parseSource(
            feed, makeResponse(tgHtml, QStringLiteral("text/html"), feed.url), now);
        REQUIRE(parsed.ok());
        CHECK(parsed.feed.title == QStringLiteral("Tide News"));
        CHECK(parsed.feed.ttlMinutes.value_or(0) >= 15);
        REQUIRE(parsed.feed.items.size() == 1);
        CHECK(parsed.feed.items[0].guid == QStringLiteral("tg-tidenews-42"));

        const auto broken = services::parseSource(
            feed, makeResponse("<html><body>Login required</body></html>",
                               QStringLiteral("text/html"), feed.url),
            now);
        CHECK(broken.outcome == services::SourceOutcome::FormatChanged);
    }

    SECTION("IMAP batch updates cursor and decodes RFC 5322 email") {
        net::ImapFetchResult batch;
        batch.status = net::ImapStatus::Ok;
        batch.uidValidity = 99;
        batch.lastUid = 105;
        batch.messages.append({105,
                               "From: Weekly News <news@example.com>\r\n"
                               "Subject: Issue #7\r\n"
                               "Message-ID: <issue-7@example.com>\r\n"
                               "Date: Sun, 20 Dec 2026 09:00:00 +0000\r\n"
                               "Content-Type: text/plain; charset=utf-8\r\n\r\n"
                               "Hello newsletter readers!\r\n"});

        Feed feed;
        feed.url = QStringLiteral("imaps://u@imap.example.com:993/Newsletters");
        feed.sourceKind = SourceKind::Imap;
        feed.sourceConfigJson = QStringLiteral(R"({"mailbox":"Newsletters","uidValidity":99,"lastUid":100})");

        const auto parsed = services::parseSource(
            feed,
            makeResponse(services::ImapAdapter::encodeBatch(batch),
                         QStringLiteral("application/x-tide-imap-batch"), feed.url),
            now);
        REQUIRE(parsed.ok());
        REQUIRE(parsed.updatedConfigJson.has_value());
        CHECK(parsed.updatedConfigJson->contains(QStringLiteral("\"lastUid\":105")));
        CHECK(parsed.feed.ttlMinutes.value_or(0) >= 15);
        REQUIRE(parsed.feed.items.size() == 1);
        CHECK(parsed.feed.items[0].title == QStringLiteral("Issue #7"));
        CHECK(parsed.feed.items[0].guid == QStringLiteral("imap:msgid:issue-7@example.com"));
    }

    CHECK(services::minPollMinutes(SourceKind::Telegram) == 15);
    CHECK(services::minPollMinutes(SourceKind::HtmlScrape) == 15);
    CHECK(services::minPollMinutes(SourceKind::Imap) == 15);
    CHECK(services::minPollMinutes(SourceKind::YouTube) == 15);
    CHECK(services::minPollMinutes(SourceKind::Mastodon) == 15);
    CHECK(services::minPollMinutes(SourceKind::GoogleNews) == 30);
    CHECK(services::minPollMinutes(SourceKind::Rss) == 0);
}

TEST_CASE("SourceRegistry detects pasted URLs and handles for specialized adapters",
          "[sources_and_formats]") {
    net::HttpFetcher fetcher;
    services::SourceRegistry registry(fetcher, nullptr);

    REQUIRE(registry.forms().size() >= 10);
    CHECK(registry.detect(QStringLiteral("https://www.youtube.com/@qtproject"))->adapterId
          == QStringLiteral("youtube"));
    CHECK(registry.detect(QStringLiteral("@alice@mastodon.social"))->adapterId
          == QStringLiteral("mastodon"));
    CHECK(registry.detect(QStringLiteral("https://bsky.app/profile/alice.bsky.social"))->adapterId
          == QStringLiteral("bluesky"));
    CHECK(registry.detect(QStringLiteral("https://t.me/s/tidenews"))->adapterId
          == QStringLiteral("telegram"));
    CHECK(registry.detect(QStringLiteral("https://www.reddit.com/r/cpp"))->adapterId
          == QStringLiteral("reddit"));
    CHECK(registry.detect(QStringLiteral("webcal://example.com/events.ics"))->adapterId
          == QStringLiteral("calendar"));

    CHECK(services::YouTubeAdapter::extractChannelId(
              R"(<meta itemprop="channelId" content="UC1234567890abcdef">)")
          == QStringLiteral("UC1234567890abcdef"));
}

TEST_CASE("formatArticlesCsv escapes RFC 4180 cells and neutralizes formula injection",
          "[sources_and_formats]") {
    storage::ExportArticle a;
    a.id = 7;
    a.feedTitle = QStringLiteral("News, \"Daily\"");
    a.title = QStringLiteral("=HYPERLINK(\"http://evil\",\"Click\")");
    a.url = QStringLiteral("https://example.com/1");
    a.author = QStringLiteral("+Admin");
    a.publishedAt = 1'798'000'000;
    a.isRead = true;
    a.isStarred = false;
    a.tags = {QStringLiteral("tech"), QStringLiteral("c++")};
    a.note = QStringLiteral("-note\nline2");
    a.text = QStringLiteral("@mention summary");

    const QByteArray csv = services::formatArticlesCsv({a});
    REQUIRE(csv.startsWith("\xEF\xBB\xBFid,feed,title,url"));
    CHECK(csv.contains("\"'=HYPERLINK(\"\"http://evil\"\",\"\"Click\"\")\""));
    CHECK(csv.contains(",'+Admin,"));
    CHECK(csv.contains("\"-note\nline2\"") == false);
    CHECK(csv.contains("\"'-note\nline2\""));
    CHECK(csv.contains("'@mention summary"));
}

}  // namespace tide
