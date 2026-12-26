// JSON Feed mapping.
#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QString>

#include "core/feed_parser.h"
#include "core/types.h"
#include "support/corpus.h"

using tide::HttpMeta;
using tide::ParsedItem;
using tide::ParseResult;
using tide::core::FeedParser;
using tide::test::readCorpus;

namespace {

HttpMeta metaAt(qint64 fetchedAt) {
    HttpMeta meta;
    meta.finalUrl = QUrl(QStringLiteral("https://json.example/feed.json"));
    meta.contentType = QStringLiteral("application/feed+json");
    meta.fetchedAt = fetchedAt;
    return meta;
}

constexpr qint64 kNow = 1800000000;

}  // namespace

TEST_CASE("test_json_feed_maps_every_field", "[json_feed]") {
    const ParseResult result =
        FeedParser::parse(readCorpus("feeds/json/feed11.json"), metaAt(kNow));
    REQUIRE(result.ok);
    CHECK(result.format == QStringLiteral("json1"));
    CHECK(result.feed.title == QStringLiteral("JSON & Sons"));
    CHECK(result.feed.siteUrl == QUrl(QStringLiteral("https://json.example/")));
    CHECK(result.feed.iconUrl == QUrl(QStringLiteral("https://json.example/favicon.ico")));
    REQUIRE(result.feed.items.size() == 3);

    const ParsedItem& first = result.feed.items.at(0);
    CHECK(first.guid == QStringLiteral("a1"));
    CHECK(first.author == QStringLiteral("Item Author"));
    CHECK(first.html == QStringLiteral("<p>Hi</p>"));
    CHECK(first.summary == QStringLiteral("Short"));
    CHECK(first.publishedAt == 1714539600);
    // The javascript: attachment is dropped.
    REQUIRE(first.enclosures.size() == 1);
    CHECK(first.enclosures.at(0).url == QUrl(QStringLiteral("https://json.example/a1.mp3")));
    CHECK(first.enclosures.at(0).mime == QStringLiteral("audio/mpeg"));
    CHECK(first.enclosures.at(0).byteLength == 4096);
    CHECK(first.enclosures.at(0).title == QStringLiteral("Audio"));

    const ParsedItem& second = result.feed.items.at(1);
    CHECK(second.guid == QStringLiteral("42"));
    CHECK(second.url == QUrl(QStringLiteral("https://elsewhere.example/x")));
    CHECK(second.html == QStringLiteral("<p>a &lt; b</p><p>next</p>"));
    CHECK(second.author == QStringLiteral("Feed Author"));
    CHECK(second.publishedAt == 1711929600);
}

TEST_CASE("test_json_feed_reads_the_version_1_author", "[json_feed]") {
    const ParseResult result =
        FeedParser::parse(readCorpus("feeds/json/feed10_author.json"), metaAt(kNow));
    REQUIRE(result.ok);
    CHECK(result.feed.items.at(0).author == QStringLiteral("Legacy"));
}

TEST_CASE("test_json_feed_guids_do_not_depend_on_the_fetch_time", "[json_feed]") {
    const QByteArray body = readCorpus("feeds/json/feed11.json");
    const ParseResult first = FeedParser::parse(body, metaAt(kNow));
    // Early enough that every date is clamped.
    const ParseResult second = FeedParser::parse(body, metaAt(1600000000));
    QStringList firstGuids;
    QStringList secondGuids;
    for (const ParsedItem& item : first.feed.items) firstGuids << item.guid;
    for (const ParsedItem& item : second.feed.items) secondGuids << item.guid;
    firstGuids.sort();
    secondGuids.sort();
    CHECK(firstGuids == secondGuids);
    CHECK(first.feed.items.at(2).guid.startsWith(QLatin1String("tide-u-")));
}

TEST_CASE("test_json_feed_rejects_other_json", "[json_feed]") {
    CHECK(FeedParser::parse("{\"items\": 3}", metaAt(kNow)).error ==
          QStringLiteral("JSON document is not a JSON Feed"));
    CHECK(FeedParser::parse("{\"items\": [", metaAt(kNow)).error ==
          QStringLiteral("Malformed JSON"));
    CHECK_FALSE(FeedParser::parse("[1,2]", metaAt(kNow)).ok);
    CHECK_FALSE(FeedParser::parse(QByteArray(100000, '{'), metaAt(kNow)).ok);
}

TEST_CASE("test_json_feed_survives_wrong_value_types", "[json_feed]") {
    const ParseResult result = FeedParser::parse(
        R"({"title":[],"authors":{},"items":[1,null,{"id":{},"title":7,"attachments":5,
            "content_html":"<p>\u0000x</p>","date_published":12}]})",
        metaAt(kNow));
    REQUIRE(result.ok);
    REQUIRE(result.feed.items.size() == 1);
    CHECK(result.feed.items.at(0).html == QStringLiteral("<p>x</p>"));
    CHECK_FALSE(result.feed.items.at(0).hasParsedDate);
    CHECK_FALSE(result.feed.items.at(0).guid.isEmpty());
}

TEST_CASE("test_json_feed_is_sniffed_from_the_body_and_the_content_type", "[json_feed]") {
    HttpMeta plain = metaAt(kNow);
    plain.contentType = QStringLiteral("text/plain");
    CHECK(FeedParser::parse("\xEF\xBB\xBF \n{\"items\":[]}", plain).ok);
    // Markup served with a JSON content type is still markup.
    const ParseResult xml = FeedParser::parse(readCorpus("feeds/rss20.xml"), metaAt(kNow));
    CHECK(xml.ok);
    CHECK(xml.format == QStringLiteral("rss2"));
}
