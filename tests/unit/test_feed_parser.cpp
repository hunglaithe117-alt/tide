// The XML feed parser against the checked-in corpus: field mapping, encodings, and hostile input.
#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QElapsedTimer>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <mach/mach.h>

#include "support/sanitizer.h"
#include "core/feed_parser.h"
#include "core/types.h"
#include "support/corpus.h"

using tide::HttpMeta;
using tide::ParsedItem;
using tide::ParseResult;
using tide::core::FeedParser;
using tide::core::kMaxFeedBytes;
using tide::test::readCorpus;

namespace {

constexpr qint64 kNow = 1800000000;

HttpMeta metaFor(const char* url, const char* contentType = "application/xml",
                 qint64 fetchedAt = kNow) {
    HttpMeta meta;
    meta.finalUrl = QUrl(QString::fromLatin1(url));
    meta.contentType = QString::fromLatin1(contentType);
    meta.fetchedAt = fetchedAt;
    return meta;
}

ParseResult parseCorpus(const char* name, const char* contentType = "application/xml") {
    return FeedParser::parse(readCorpus(name),
                             metaFor("https://two.example/feed.xml", contentType));
}

ParseResult parseItems(const QByteArray& items, qint64 fetchedAt = kNow) {
    return FeedParser::parse(
        "<rss version=\"2.0\"><channel><title>T</title>" + items + "</channel></rss>",
        metaFor("https://t.example/feed", "text/xml", fetchedAt));
}

QUrl url(const char* text) {
    return QUrl(QString::fromLatin1(text));
}

qint64 residentBytes() {
    mach_task_basic_info info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    REQUIRE(task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info),
                      &count) == KERN_SUCCESS);
    return static_cast<qint64>(info.resident_size);
}

}  // namespace

TEST_CASE("test_feed_parser_reads_rss_091", "[feed_parser]") {
    const ParseResult result = parseCorpus("feeds/rss091.xml");
    INFO(result.error.toStdString());
    // It names an external DTD, which is not an external entity and must not be a reason to refuse.
    REQUIRE(result.ok);
    CHECK(result.format == QStringLiteral("rss2"));
    CHECK(result.feed.title == QStringLiteral("Old News"));
    CHECK(result.feed.description == QStringLiteral("A feed from 1999 or so"));
    CHECK(result.feed.iconUrl == url("http://old.example/logo.gif"));
    REQUIRE(result.feed.items.size() == 2);
    CHECK(result.feed.items.at(0).title == QString::fromUtf8("First édition"));
    CHECK(result.feed.items.at(0).html == QStringLiteral("One <b>bold</b> word"));
    CHECK(result.feed.items.at(0).summary == QStringLiteral("One bold word"));
    CHECK_FALSE(result.feed.items.at(0).hasParsedDate);
}

TEST_CASE("test_feed_parser_reads_rss_10", "[feed_parser]") {
    const ParseResult result = parseCorpus("feeds/rss10.rdf");
    REQUIRE(result.ok);
    CHECK(result.format == QStringLiteral("rss1"));
    CHECK(result.feed.title == QStringLiteral("RDF Site"));
    CHECK(result.feed.siteUrl == url("http://rdf.example/"));
    CHECK(result.feed.iconUrl == url("http://rdf.example/icon.png"));
    CHECK(result.feed.ttlMinutes == 720);
    REQUIRE(result.feed.items.size() == 2);
    // The undated item counts as fetched now, so it comes first.
    CHECK(result.feed.items.at(0).guid == QStringLiteral("http://rdf.example/b"));

    const ParsedItem& item = result.feed.items.at(1);
    CHECK(item.guid == QStringLiteral("urn:rdf:item:1"));
    CHECK(item.url == url("http://rdf.example/a"));
    CHECK(item.author == QStringLiteral("Ada"));
    CHECK(item.html == QStringLiteral("<p>Full text</p>"));
    CHECK(item.summary == QStringLiteral("Short text"));
    CHECK(item.publishedAt == 1704161045);
    REQUIRE(item.enclosures.size() == 1);
    CHECK(item.enclosures.at(0).url == url("http://rdf.example/a.mp3"));
    CHECK(item.enclosures.at(0).mime == QStringLiteral("audio/mpeg"));
    CHECK(item.enclosures.at(0).byteLength == 1234);
}

TEST_CASE("test_feed_parser_reads_rss_20", "[feed_parser]") {
    const ParseResult result = parseCorpus("feeds/rss20.xml");
    REQUIRE(result.ok);
    CHECK(result.feed.title == QStringLiteral("Two & Co"));
    CHECK(result.feed.siteUrl == url("https://two.example/"));
    CHECK(result.feed.iconUrl == url("https://two.example/logo.png"));
    CHECK(result.feed.ttlMinutes == 45);
    REQUIRE(result.feed.items.size() == 2);

    const ParsedItem& item = result.feed.items.at(0);
    CHECK(item.title == QString::fromUtf8("Generic bold std::vector<int> it’s"));
    CHECK(item.guid == QStringLiteral("post-1"));
    CHECK(item.url == url("https://two.example/posts/1?a=1&b=2"));
    CHECK(item.author == QStringLiteral("Grace Hopper"));
    // Sanitizing is not the parser's job.
    CHECK(item.html == QStringLiteral("<p>Full <script>alert(1)</script> body</p>"));
    CHECK(item.summary == QStringLiteral("Short summary & more"));
    CHECK(item.publishedAt == 1704182645);
    REQUIRE(item.enclosures.size() == 4);
    CHECK(item.enclosures.at(0).url == url("https://two.example/audio/1.mp3"));
    CHECK(item.enclosures.at(0).byteLength == 1048576);
    QStringList described;
    for (const tide::ParsedEnclosure& enclosure : item.enclosures) {
        described << enclosure.url.toString() + QLatin1Char(' ') + enclosure.mime +
                         QLatin1Char(' ') + enclosure.title;
    }
    CHECK(described.contains(QStringLiteral("https://cdn.example/v.mp4 video/mp4 Clip")));
    CHECK(described.contains(QStringLiteral("https://cdn.example/v2 video/* ")));
    CHECK(described.contains(QStringLiteral("https://cdn.example/t.jpg image/* ")));

    const ParsedItem& second = result.feed.items.at(1);
    CHECK(second.url == url("https://two.example/posts/2"));
    CHECK(second.author == QStringLiteral("plain@two.example"));
    CHECK(second.html == QStringLiteral("Only a description"));
}

TEST_CASE("test_feed_parser_reads_every_atom_text_type", "[feed_parser]") {
    const ParseResult result = parseCorpus("feeds/atom10.xml");
    REQUIRE(result.ok);
    CHECK(result.format == QStringLiteral("atom1"));
    CHECK(result.feed.title == QStringLiteral("Atom & friends"));
    CHECK(result.feed.description == QStringLiteral("All text types"));
    CHECK(result.feed.siteUrl == url("https://atom.example/"));
    CHECK(result.feed.iconUrl == url("https://two.example/favicon.ico"));
    REQUIRE(result.feed.items.size() == 4);

    const ParsedItem& text = result.feed.items.at(0);
    CHECK(text.title == QStringLiteral("Use of <T> in C++"));
    CHECK(text.author == QStringLiteral("Feed Author"));
    CHECK(text.publishedAt == 1709287200);
    CHECK(text.html == QStringLiteral("<p>Line &lt;one&gt;</p><p>Second paragraph</p>"));
    CHECK(text.summary == QStringLiteral("Plain summary"));
    REQUIRE(text.enclosures.size() == 1);
    CHECK(text.enclosures.at(0).title == QStringLiteral("Episode"));
    CHECK(text.enclosures.at(0).byteLength == 77);

    const ParsedItem& xhtml = result.feed.items.at(1);
    CHECK(xhtml.title == QStringLiteral("An xhtml title"));
    CHECK(xhtml.author == QStringLiteral("Entry Author"));
    CHECK(xhtml.html ==
          QString::fromUtf8("<p>Fish &amp; chips\u00A0<b>now</b><br></p><div></div>"));

    CHECK(result.feed.items.at(2).html == QStringLiteral("<p>Hello</p>"));
    CHECK(result.feed.items.at(3).html == QStringLiteral("<p>From &lt;summary&gt;</p>"));
    CHECK(result.feed.items.at(3).summary == QStringLiteral("From <summary>"));
}

TEST_CASE("test_feed_parser_resolves_nested_xml_base", "[feed_parser]") {
    const ParseResult result = parseCorpus("feeds/relative_links_xml_base.atom");
    REQUIRE(result.ok);
    CHECK(result.feed.siteUrl == url("https://base.example/blog/index.html"));
    REQUIRE(result.feed.items.size() == 3);
    const ParsedItem& item = result.feed.items.at(0);
    CHECK(item.url == url("https://base.example/blog/2024/post.html"));
    REQUIRE(item.enclosures.size() == 1);
    CHECK(item.enclosures.at(0).url == url("https://base.example/blog/2024/media/a.mp3"));
    CHECK(item.html ==
          QStringLiteral(
              "<a href=\"https://base.example/blog/2024/assets/page.html\">p</a>"
              "<img src=\"https://base.example/root.png\">"
              "<span><a href=\"https://base.example/blog/2024/assets/deep/x.html\">x</a></span>"
              "<a href=\"https://base.example/blog/2024/assets/after.html\">a</a>"
              "<a href=\"#note\">n</a>"));
    CHECK(result.feed.items.at(1).url == url("https://base.example/blog/other.html"));
    // A file: base is ignored, not inherited.
    CHECK(result.feed.items.at(2).url == url("https://base.example/blog/passwd"));
}

TEST_CASE("test_feed_parser_resolves_relative_links_against_the_final_url", "[feed_parser]") {
    const ParseResult result = parseItems(
        "<item><link>/a</link></item>"
        "<item><guid>j</guid><link>javascript:alert(1)</link>"
        "<enclosure url=\"file:///etc/passwd\"/></item>");
    REQUIRE(result.feed.items.size() == 2);
    CHECK(result.feed.items.at(0).url == url("https://t.example/a"));
    CHECK(result.feed.items.at(1).url.isEmpty());
    CHECK(result.feed.items.at(1).enclosures.isEmpty());
}

TEST_CASE("test_feed_parser_decodes_every_encoding", "[feed_parser]") {
    const auto title = [](const ParseResult& result) {
        REQUIRE(result.ok);
        REQUIRE_FALSE(result.feed.items.isEmpty());
        return result.feed.items.at(0).title;
    };
    CHECK(title(parseCorpus("feeds/encoding_utf8_bom.xml")) == QString::fromUtf8("Phở bò"));
    // The mark outranks a wrong header.
    CHECK(title(parseCorpus("feeds/encoding_utf8_bom.xml", "text/xml; charset=iso-8859-1")) ==
          QString::fromUtf8("Phở bò"));
    CHECK(title(parseCorpus("feeds/encoding_iso8859_1.xml")) == QString::fromUtf8("Café crème"));
    // Servers that add "utf-8" to everything must not break a correctly declared body.
    CHECK(title(parseCorpus("feeds/encoding_iso8859_1.xml", "text/xml; charset=utf-8")) ==
          QString::fromUtf8("Café crème"));
    CHECK(title(parseCorpus("feeds/encoding_windows_1252.xml")) ==
          QString::fromUtf8("“Quoted” – €5"));
}

TEST_CASE("test_feed_parser_uses_the_charset_from_content_type", "[feed_parser]") {
    const QByteArray body =
        "<rss version=\"2.0\"><channel><title>T</title><item><title>caf\xE9</title></item>"
        "</channel></rss>";
    const auto title = [&](const char* contentType) {
        const ParseResult result =
            FeedParser::parse(body, metaFor("https://t.example/", contentType));
        REQUIRE(result.feed.items.size() == 1);
        return result.feed.items.at(0).title;
    };
    CHECK(title("text/xml; charset=ISO-8859-1") == QString::fromUtf8("café"));
    CHECK(title("text/xml;charset=\"windows-1252\"; x=y") == QString::fromUtf8("café"));
    // An unknown charset is ignored instead of failing the feed.
    CHECK(title("text/xml; charset=no-such-thing").startsWith(QLatin1String("caf")));
}

TEST_CASE("test_feed_parser_reads_utf_16", "[feed_parser]") {
    const QString text = QString::fromUtf8(
        "<?xml version=\"1.0\" encoding=\"UTF-16\"?><rss><channel><title>T</title>"
        "<item><title>Việt</title></item></channel></rss>");
    QByteArray body("\xFF\xFE");
    body.append(reinterpret_cast<const char*>(text.utf16()), text.size() * 2);
    for (const char* contentType : {"text/xml", "text/xml; charset=utf-8"}) {
        const ParseResult result =
            FeedParser::parse(body, metaFor("https://t.example/", contentType));
        REQUIRE(result.feed.items.size() == 1);
        CHECK(result.feed.items.at(0).title == QString::fromUtf8("Việt"));
    }
}

TEST_CASE("test_feed_parser_recovers_from_malformed_utf8", "[feed_parser]") {
    const ParseResult result = parseCorpus("feeds/encoding_malformed_utf8.xml");
    REQUIRE(result.ok);
    REQUIRE(result.feed.items.size() == 2);
    CHECK(result.feed.items.at(0).title.startsWith(QLatin1String("Bad")));
    CHECK(result.feed.items.at(1).title == QStringLiteral("After"));
}

TEST_CASE("test_feed_parser_date_rules", "[feed_parser]") {
    const ParseResult result = parseCorpus("feeds/dates.xml");
    REQUIRE(result.feed.items.size() == 5);
    const auto find = [&](const char* guid) {
        for (const ParsedItem& item : result.feed.items) {
            if (item.guid == QLatin1String(guid)) return item;
        }
        FAIL("no item " << guid);
        return ParsedItem{};
    };
    CHECK(find("est").publishedAt == 1704182645);
    CHECK(find("pdt").publishedAt == 1719914640);

    const ParsedItem future = find("future");
    CHECK(future.hasParsedDate);
    CHECK(future.publishedAt == kNow);
    CHECK(future.rawPublishedAt == 4070908800);

    const ParsedItem bad = find("bad");
    CHECK_FALSE(bad.hasParsedDate);
    CHECK(bad.publishedAt == 0);
    CHECK(bad.rawPublishedAt == 0);
}

TEST_CASE("test_feed_parser_clamps_only_beyond_one_day_ahead", "[feed_parser]") {
    const QByteArray item = "<item><guid>1</guid><pubDate>2024-01-02T00:00:00Z</pubDate></item>";
    constexpr qint64 published = 1704153600;
    CHECK(parseItems(item, published - 86400).feed.items.at(0).publishedAt == published);
    CHECK(parseItems(item, published - 86401).feed.items.at(0).publishedAt == published - 86401);
    CHECK(parseItems(item, 0).feed.items.at(0).publishedAt == published);
}

TEST_CASE("test_feed_parser_guids_do_not_depend_on_the_fetch_time", "[feed_parser]") {
    const QByteArray items =
        "<item><title>No date</title></item>"
        "<item><title>Future</title><pubDate>2099-01-01</pubDate></item>";
    const ParseResult first = parseItems(items, kNow);
    const ParseResult second = parseItems(items, kNow + 5000);
    REQUIRE(first.feed.items.size() == 2);
    for (qsizetype index = 0; index < 2; ++index) {
        CHECK(first.feed.items.at(index).guid.startsWith(QLatin1String("tide-f-")));
        CHECK(first.feed.items.at(index).guid == second.feed.items.at(index).guid);
    }
}

TEST_CASE("test_feed_parser_keeps_the_newest_300_items", "[feed_parser]") {
    // Oldest first, with every date used twice.
    QByteArray items;
    for (int index = 0; index < 400; ++index) {
        const int minute = index / 2;
        items += "<item><guid>" + QByteArray::number(index) + "</guid><pubDate>2024-01-02T" +
                 QByteArray::number(minute / 60).rightJustified(2, '0') + ':' +
                 QByteArray::number(minute % 60).rightJustified(2, '0') + ":00Z</pubDate></item>";
    }
    const ParseResult result = parseItems(items);
    REQUIRE(result.feed.items.size() == 300);
    // Ties keep the order of the feed.
    CHECK(result.feed.items.at(0).guid == QStringLiteral("398"));
    CHECK(result.feed.items.at(1).guid == QStringLiteral("399"));
    CHECK(result.feed.items.at(299).guid == QStringLiteral("101"));
}

TEST_CASE("test_feed_parser_limits_the_summary_to_400_characters", "[feed_parser]") {
    const ParseResult result = parseItems("<item><description>" + QByteArray("ab ").repeated(1000) +
                                          "</description></item>");
    const QString summary = result.feed.items.at(0).summary;
    CHECK(summary.size() <= 400);
    CHECK(summary.size() >= 398);
}

TEST_CASE("test_feed_parser_rejects_external_entities", "[feed_parser]") {
    for (const char* name : {"feeds/xxe_file_disclosure.xml", "feeds/xxe_parameter_entity.xml"}) {
        const ParseResult result = parseCorpus(name);
        CHECK_FALSE(result.ok);
        CHECK(result.error == QStringLiteral("External entity declaration rejected"));
        CHECK(result.feed.items.isEmpty());
        CHECK(result.feed.title.isEmpty());
    }
}

TEST_CASE("test_feed_parser_rejects_billion_laughs_quickly", "[feed_parser]") {
    const QByteArray body = readCorpus("feeds/billion_laughs.xml");
    const HttpMeta meta = metaFor("https://t.example/");
    const qint64 before = residentBytes();
    QElapsedTimer timer;
    timer.start();
    const ParseResult result = FeedParser::parse(body, meta);
    const qint64 elapsed = timer.elapsed();
    CHECK_FALSE(result.ok);
    CHECK(elapsed < 50);
    CHECK(residentBytes() - before < 50 * 1024 * 1024);
}

TEST_CASE("test_feed_parser_rejects_entity_bombs_in_attributes_and_empty_ones", "[feed_parser]") {
    // Expands to nothing, 10^9 times.
    QByteArray declarations = "<!ENTITY e0 \"\">";
    for (int level = 1; level < 10; ++level) {
        const QByteArray previous = "&e" + QByteArray::number(level - 1) + ';';
        declarations +=
            "<!ENTITY e" + QByteArray::number(level) + " \"" + previous.repeated(10) + "\">";
    }
    const QByteArray start = "<!DOCTYPE rss [" + declarations + "]><rss><channel>";
    const HttpMeta meta = metaFor("https://t.example/");
    QElapsedTimer timer;
    timer.start();
    CHECK_FALSE(FeedParser::parse(start + "<title>&e9;</title></channel></rss>", meta).ok);
    CHECK_FALSE(FeedParser::parse(start + "<item><title>x</title><enclosure url=\"&e9;\"/></item>"
                                          "</channel></rss>",
                                  meta)
                    .ok);
    CHECK_FALSE(FeedParser::parse("<!DOCTYPE rss [<!ENTITY a \"&b;\"><!ENTITY b \"&a;\">]>"
                                  "<rss><channel><title>&a;</title></channel></rss>",
                                  meta)
                    .ok);
    CHECK(timer.elapsed() < 150);
}

TEST_CASE("test_feed_parser_accepts_cdata_that_mentions_entities", "[feed_parser]") {
    const ParseResult result = parseCorpus("feeds/cdata_mentions_entity.xml");
    REQUIRE(result.ok);
    REQUIRE(result.feed.items.size() == 1);
    CHECK(result.feed.items.at(0).html.contains(
        QStringLiteral("<!ENTITY xxe SYSTEM \"file:///etc/passwd\">")));
}

TEST_CASE("test_feed_parser_expands_internal_entities", "[feed_parser]") {
    const ParseResult result = parseCorpus("feeds/internal_entity.xml");
    REQUIRE(result.ok);
    CHECK(result.feed.title == QStringLiteral("Tide & Co"));
    CHECK(result.feed.items.at(0).title == QStringLiteral("a b by Tide & Co"));
}

TEST_CASE("test_feed_parser_keeps_markup_after_an_undeclared_entity", "[feed_parser]") {
    const ParseResult result = parseCorpus("feeds/undeclared_entities.xml");
    REQUIRE(result.ok);
    REQUIRE(result.feed.items.size() == 2);
    CHECK(result.feed.items.at(0).title == QString::fromUtf8("One — two &bogus; €"));
    CHECK(result.feed.items.at(0).html == QStringLiteral("x <p>y</p> &amp; z"));
    CHECK(result.feed.items.at(1).html == QStringLiteral("<p>still markup</p>"));
}

TEST_CASE("test_feed_parser_keeps_unescaped_ampersands", "[feed_parser]") {
    const ParseResult result = parseItems(
        "<item><title>AT&T & co &amp; &#8364;</title><link>https://t.example/?a=1&b=2&c=3</link>"
        "<description><![CDATA[a && b &amp; c]]></description>"
        "<enclosure url=\"https://t.example/f?x=1&y=2\"/></item><!-- & -->");
    REQUIRE(result.feed.items.size() == 1);
    const ParsedItem& item = result.feed.items.at(0);
    CHECK(item.title == QString::fromUtf8("AT&T & co & €"));
    CHECK(item.url == url("https://t.example/?a=1&b=2&c=3"));
    CHECK(item.html == QStringLiteral("a && b &amp; c"));
    CHECK(item.enclosures.at(0).url == url("https://t.example/f?x=1&y=2"));
}

TEST_CASE("test_feed_parser_drops_the_item_cut_off_by_truncation", "[feed_parser]") {
    const ParseResult result = parseCorpus("feeds/truncated.xml");
    REQUIRE(result.ok);
    REQUIRE(result.feed.items.size() == 2);
    CHECK(result.feed.items.at(0).title == QStringLiteral("Whole"));
    CHECK(result.feed.items.at(1).title == QStringLiteral("Also whole"));
}

TEST_CASE("test_feed_parser_reads_undeclared_prefixes", "[feed_parser]") {
    const ParseResult result = parseCorpus("feeds/undeclared_prefix.xml");
    REQUIRE(result.feed.items.size() == 1);
    CHECK(result.feed.items.at(0).author == QStringLiteral("Someone"));
    CHECK(result.feed.items.at(0).html == QStringLiteral("<p>full</p>"));
}

TEST_CASE("test_feed_parser_enforces_the_size_limit", "[feed_parser]") {
    // Built here rather than checked in as an 11 MB file.
    const QByteArray start = "<rss><channel><title>T</title><item><title>x</title></item><!--";
    const QByteArray end = "--></channel></rss>";
    const auto bodyOf = [&](qsizetype size) {
        return start + QByteArray(size - start.size() - end.size(), 'a') + end;
    };
    const HttpMeta meta = metaFor("https://t.example/");
    CHECK(FeedParser::parse(bodyOf(11 * 1024 * 1024), meta).error ==
          QStringLiteral("Feed exceeds the 10 MB size limit"));
    CHECK_FALSE(FeedParser::parse(bodyOf(kMaxFeedBytes + 1), meta).ok);
}

TEST_CASE("test_feed_parser_explains_rejections_without_quoting_the_body", "[feed_parser]") {
    const HttpMeta meta = metaFor("https://t.example/");
    CHECK(FeedParser::parse("", meta).error == QStringLiteral("Empty response body"));
    CHECK(FeedParser::parse("\xEF\xBB\xBF \n", meta).error ==
          QStringLiteral("Empty response body"));
    CHECK(FeedParser::parse("<html><body>secret</body></html>", meta).error ==
          QStringLiteral("Not a recognized feed format"));
    CHECK(FeedParser::parse("<rss></rss>", meta).error ==
          QStringLiteral("RSS feed has no channel"));
    CHECK(FeedParser::parse("secret", meta).error == QStringLiteral("Malformed XML"));
}

TEST_CASE("test_feed_parser_survives_hostile_shapes", "[feed_parser]") {
    const HttpMeta meta = metaFor("https://t.example/");
    // Deeper than libxml2 allows: refused, not a stack overflow.
    CHECK_FALSE(
        FeedParser::parse("<rss><channel><item><title>" + QByteArray("<a>").repeated(200000), meta)
            .ok);

    QElapsedTimer timer;
    timer.start();
    CHECK(parseItems(QByteArray("<item/>").repeated(500000)).feed.items.isEmpty());
    CHECK(parseItems("<item><title>" + QByteArray("&lt;a \"").repeated(200000) +
                     "</title><description>" + QByteArray("&lt;a \"").repeated(200000) +
                     "</description></item>")
              .ok);
    CHECK(timer.elapsed() < 5000 * tide::test::kTimeScale);
}
