// OPML parsing and writing without a database.
#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QElapsedTimer>
#include <QString>
#include <QStringList>

#include "core/types.h"
#include "services/opml_document.h"
#include "support/corpus.h"

using tide::services::OpmlDocument;
using tide::services::OpmlFailure;
using tide::services::OpmlFeed;
using tide::services::OpmlFolder;
using tide::services::opmlFromFailures;
using tide::services::OpmlParseResult;
using tide::services::parseOpml;
using tide::services::serializeOpml;
using tide::test::readCorpus;

namespace {

QString pathOf(const OpmlDocument& document, int folder) {
    QStringList names;
    for (; folder >= 0; folder = document.folders.at(folder).parent) {
        names.prepend(document.folders.at(folder).name);
    }
    return names.join(QLatin1Char('/'));
}

QByteArray wrap(const QByteArray& body) {
    return "<opml version=\"2.0\"><head/><body>" + body + "</body></opml>";
}

// `levels` nested folders named 1, 2, ... with one feed inside the innermost.
QByteArray nested(int levels) {
    QByteArray body;
    for (int level = 1; level <= levels; ++level) {
        body += "<outline text=\"" + QByteArray::number(level) + "\">";
    }
    body += "<outline type=\"rss\" text=\"Deep\" xmlUrl=\"https://deep.example/\"/>";
    return wrap(body + QByteArray("</outline>").repeated(levels));
}

}  // namespace

TEST_CASE("test_opml_document_reads_a_nested_export", "[opml_document]") {
    const OpmlParseResult result = parseOpml(readCorpus("opml/feeder_export.opml"));
    REQUIRE(result.ok());
    CHECK(result.failures.isEmpty());
    CHECK(result.document.title == QStringLiteral("Feeder export"));
    REQUIRE(result.document.folders.size() == 4);
    REQUIRE(result.document.feeds.size() == 4);

    const OpmlFeed& root = result.document.feeds.at(0);
    CHECK(root.folder == -1);
    CHECK(root.siteUrl == QStringLiteral("https://root.example/"));
    CHECK(pathOf(result.document, result.document.feeds.at(1).folder) ==
          QString::fromUtf8("Tin tức/Công nghệ/日本語"));

    const OpmlFeed& renamed = result.document.feeds.at(2);
    CHECK(renamed.title == QStringLiteral("Publisher & Co"));
    CHECK(renamed.customTitle == QStringLiteral("My name for it"));
    CHECK(renamed.url == QStringLiteral("https://tech.example/rss?a=1&b=2"));
    CHECK(pathOf(result.document, result.document.feeds.at(3).folder) ==
          QString::fromUtf8("Tin tức"));
}

TEST_CASE("test_opml_document_reports_unusable_urls", "[opml_document]") {
    const OpmlParseResult result = parseOpml(readCorpus("opml/invalid_urls.opml"));
    REQUIRE(result.ok());
    QStringList reasons;
    for (const OpmlFailure& failure : result.failures) {
        reasons << failure.title + QLatin1String(": ") + failure.reason;
        CHECK(failure.folderPath == QStringList{QStringLiteral("Mixed")});
    }
    CHECK(reasons == QStringList{QStringLiteral("Script: invalid scheme 'javascript:'"),
                                 QStringLiteral("Ftp: invalid scheme 'ftp:'"),
                                 QStringLiteral("No url: missing feed URL"),
                                 QStringLiteral("No host: invalid URL"),
                                 QStringLiteral("Relative: invalid URL")});
    REQUIRE(result.document.feeds.size() == 2);
    CHECK(result.document.feeds.at(1).title == QStringLiteral("https://untitled.example/feed"));
}

TEST_CASE("test_opml_document_limits_folder_depth", "[opml_document]") {
    const OpmlParseResult allowed = parseOpml(nested(tide::core::kMaxFolderDepth));
    CHECK(allowed.failures.isEmpty());
    CHECK(allowed.document.feeds.size() == 1);
    CHECK(allowed.document.folders.size() == tide::core::kMaxFolderDepth);

    const OpmlParseResult refused = parseOpml(nested(tide::core::kMaxFolderDepth + 1));
    REQUIRE(refused.ok());
    CHECK(refused.document.feeds.isEmpty());
    CHECK(refused.document.folders.size() == tide::core::kMaxFolderDepth);
    REQUIRE(refused.failures.size() == 1);
    CHECK(refused.failures.at(0).reason.contains(QStringLiteral("32 levels")));

    // A retry puts the feed into the deepest folder allowed.
    const OpmlParseResult retried = opmlFromFailures(refused.failures);
    CHECK(retried.failures.isEmpty());
    REQUIRE(retried.document.feeds.size() == 1);
    CHECK(retried.document.feeds.at(0).folder == tide::core::kMaxFolderDepth - 1);
}

TEST_CASE("test_opml_document_retry_checks_again_and_keeps_folders", "[opml_document]") {
    QVector<OpmlFailure> items = parseOpml(readCorpus("opml/invalid_urls.opml")).failures;
    items[0].url = QStringLiteral("https://fixed.example/feed");
    const OpmlParseResult result = opmlFromFailures(items);
    CHECK(result.failures.size() == 4);
    REQUIRE(result.document.feeds.size() == 1);
    REQUIRE(result.document.folders.size() == 1);
    CHECK(pathOf(result.document, result.document.feeds.at(0).folder) == QStringLiteral("Mixed"));
}

TEST_CASE("test_opml_document_refuses_unusable_files", "[opml_document]") {
    CHECK(parseOpml("").error == QStringLiteral("The file is empty"));
    CHECK(parseOpml("<rss/>").error == QStringLiteral("The file is not an OPML document"));
    CHECK(parseOpml("not xml").error.startsWith(QStringLiteral("The file is not valid XML")));
    CHECK(parseOpml(QByteArray(tide::services::kMaxOpmlBytes + 1, ' ') + "x").error ==
          QStringLiteral("The file is larger than 10 MB"));

    // Cut in the middle: nothing is returned that could pass for a complete import.
    const QByteArray whole = readCorpus("opml/feeder_export.opml");
    const OpmlParseResult cut = parseOpml(whole.left(whole.size() / 2));
    CHECK_FALSE(cut.ok());
    CHECK(cut.document.feeds.isEmpty());
}

TEST_CASE("test_opml_document_refuses_entity_expansion", "[opml_document]") {
    QElapsedTimer timer;
    timer.start();
    CHECK_FALSE(parseOpml(readCorpus("opml/billion_laughs.opml")).ok());
    CHECK(timer.elapsed() < 50);
    CHECK_FALSE(parseOpml("<!DOCTYPE opml [<!ENTITY x SYSTEM \"file:///etc/passwd\">]>"
                          "<opml><body><outline text=\"&x;\"/></body></opml>")
                    .ok());
}

TEST_CASE("test_opml_document_refuses_even_a_harmless_entity", "[opml_document]") {
    CHECK(parseOpml("<!DOCTYPE opml [<!ENTITY x \"y\">]><opml><body/></opml>").error ==
          QStringLiteral("The file declares XML entities, which are not allowed"));
    CHECK(parseOpml("<!DOCTYPE opml><opml><body/></opml>").ok());
}

TEST_CASE("test_opml_document_survives_extreme_nesting", "[opml_document]") {
    const OpmlParseResult result = parseOpml(nested(100000));
    REQUIRE(result.ok());
    CHECK(result.document.folders.size() == tide::core::kMaxFolderDepth);
    CHECK(result.failures.size() == 1);
}

TEST_CASE("test_opml_document_accepts_exporter_quirks", "[opml_document]") {
    const OpmlParseResult result = parseOpml(
        wrap("<outline title=\"Only title\"><outline xmlurl=\"https://a.example/x y\"/></outline>"
             "<outline type=\"folder\" text=\"Typed\"/><outline/>"));
    REQUIRE(result.document.folders.size() == 3);
    CHECK(result.document.folders.at(0).name == QStringLiteral("Only title"));
    CHECK(result.document.folders.at(1).name == QStringLiteral("Typed"));
    CHECK(result.document.folders.at(2).name == QStringLiteral("Untitled folder"));
    REQUIRE(result.document.feeds.size() == 1);
    CHECK(result.document.feeds.at(0).url == QStringLiteral("https://a.example/x%20y"));
}

TEST_CASE("test_opml_document_round_trips", "[opml_document]") {
    OpmlDocument document;
    document.title = QStringLiteral("Subs");
    document.createdAt = 1704164645;
    document.folders = {OpmlFolder{-1, QString::fromUtf8("Tin <tức> & \"báo\" 😀")},
                        OpmlFolder{0, QStringLiteral("Child")},
                        OpmlFolder{-1, QStringLiteral("Z")}};
    document.feeds = {
        OpmlFeed{1, QStringLiteral("T"), QStringLiteral("Mine"),
                 QStringLiteral("https://a.example/?a=1&b=2"),
                 QStringLiteral("https://a.example/")},
        OpmlFeed{-1, QStringLiteral("Root"), {}, QStringLiteral("https://b.example/"), {}}};
    const QByteArray bytes = serializeOpml(document);
    CHECK(bytes.startsWith("<?xml version=\"1.0\" encoding=\"UTF-8\"?>"));
    CHECK(bytes.contains("Tue, 02 Jan 2024 03:04:05 GMT"));

    const OpmlParseResult parsed = parseOpml(bytes);
    REQUIRE(parsed.ok());
    REQUIRE(parsed.document.folders.size() == 3);
    CHECK(parsed.document.folders.at(0).name == document.folders.at(0).name);
    CHECK(parsed.document.feeds.size() == 2);
    CHECK(parsed.document.feeds.at(0).customTitle == QStringLiteral("Mine"));

    OpmlDocument again = parsed.document;
    again.createdAt = document.createdAt;
    CHECK(serializeOpml(again) == bytes);
}

TEST_CASE("test_opml_document_writes_valid_xml_for_any_text", "[opml_document]") {
    OpmlDocument document;
    // A control character, a lone surrogate, and a folder that names itself as its parent.
    document.folders = {OpmlFolder{0, QStringLiteral("a\x01") + QChar(0xD800) + QChar(u'b')}};
    document.feeds = {
        OpmlFeed{0, QStringLiteral("x\x02y"), {}, QStringLiteral("https://a.example/"), {}},
        OpmlFeed{99, QStringLiteral("z"), {}, QStringLiteral("https://b.example/"), {}}};
    const OpmlParseResult parsed = parseOpml(serializeOpml(document));
    INFO(parsed.error.toStdString());
    REQUIRE(parsed.ok());
    CHECK(parsed.document.folders.at(0).name == QStringLiteral("ab"));
    CHECK(parsed.document.feeds.size() == 2);
}
