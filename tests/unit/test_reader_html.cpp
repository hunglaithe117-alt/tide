#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QUrl>

#include "core/html_sanitizer.h"
#include "core/reader_html.h"

using tide::Enclosure;
using tide::core::imageFromPlaceholderLink;
using tide::core::prepareHtmlForTextBrowser;
using tide::core::ReaderHtmlOptions;

namespace {

const QUrl kBase(QStringLiteral("https://example.com/articles/post.html"));

std::string prepare(const char* html, const ReaderHtmlOptions& options = {}) {
    return prepareHtmlForTextBrowser(QString::fromUtf8(html), kBase, options).toStdString();
}

Enclosure enclosure(const char* url, const char* mime, const char* title = "") {
    Enclosure item;
    item.url = QString::fromUtf8(url);
    item.mime = QString::fromUtf8(mime);
    item.title = QString::fromUtf8(title);
    return item;
}

QString readFile(const QString& path) {
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly));
    return QString::fromUtf8(file.readAll());
}

}  // namespace

TEST_CASE("test_reader_html_corpus_matches_the_golden_twins", "[reader_html]") {
    const QString root = QStringLiteral(TIDE_SOURCE_DIR "/tests/corpus/html/reader/");
    const QString outDir = qEnvironmentVariable("TIDE_CORPUS_OUT");
    int cases = 0;
    for (const QString& file : QDir(root).entryList({QStringLiteral("*.html")}, QDir::Files)) {
        if (file.endsWith(QLatin1String(".expected.html"))) {
            continue;
        }
        ++cases;
        const QString input = readFile(root + file);
        const QString actual = prepareHtmlForTextBrowser(input, kBase);
        const QString expected =
            QFileInfo(file).completeBaseName() + QStringLiteral(".expected.html");
        if (!outDir.isEmpty()) {
            QFile out(outDir + QStringLiteral("/reader/") + expected);
            REQUIRE(out.open(QIODevice::WriteOnly));
            out.write(actual.toUtf8());
            continue;
        }
        INFO(file.toStdString());
        CHECK(actual.toStdString() == readFile(root + expected).toStdString());

        // In the app the input has been through the sanitizer first; that must not change much.
        const QString stored = tide::core::HtmlSanitizer::sanitize(input, kBase).sanitizedHtml;
        CHECK(prepareHtmlForTextBrowser(stored, kBase).toStdString() == actual.toStdString());
        for (const char* gone : {"<picture", "<source", "srcset", "<video", "<audio",
                                 "data:", "javascript:", "onclick", "<script"}) {
            CHECK(!actual.contains(QLatin1String(gone)));
        }
    }
    CHECK(cases >= 7);
}

TEST_CASE("test_reader_html_picture_prefers_800_to_1200_px", "[reader_html]") {
    const auto pick = [](const char* srcset) {
        return prepare((std::string("<picture><source srcset='") + srcset +
                        "'><img src='https://c.test/f.png'></picture>")
                           .c_str());
    };
    const auto image = [](const char* name) {
        return std::string("<img src=\"https://c.test/") + name + "\" alt=\"\">";
    };
    CHECK(pick("https://c.test/a 799w, https://c.test/b 800w, https://c.test/c 1200w, "
               "https://c.test/d 1201w") == image("c"));
    CHECK(pick("https://c.test/a 400w, https://c.test/b 2000w, https://c.test/c 1600w") ==
          image("c"));
    CHECK(pick("https://c.test/a 400w, https://c.test/b 640w") == image("b"));
    CHECK(pick("https://c.test/a 1000w, https://c.test/b 1000w") == image("a"));
    CHECK(pick("javascript:x 1000w") == image("f.png"));
}

TEST_CASE("test_reader_html_enclosures_become_cards_in_order", "[reader_html]") {
    ReaderHtmlOptions options;
    options.enclosures = {
        enclosure("https://c.test/ep1.mp3", "audio/mpeg", "Episode <1>"),
        enclosure("https://c.test/paper.pdf", "application/octet-stream"),
        enclosure("https://c.test/thumb.jpg", "image/jpeg"),
        enclosure("javascript:alert(1)", "audio/mpeg"),
        enclosure("https://c.test/data.zip", ""),
    };
    CHECK(prepare("<p>x</p>", options) ==
          "<p>x</p>"
          "<div class=\"media-card\"><a href=\"https://c.test/ep1.mp3\">"
          "▶ Play Audio in Browser</a> <span class=\"media-card__title\">Episode &lt;1&gt;"
          "</span></div>"
          "<div class=\"media-card\"><a href=\"https://c.test/paper.pdf\">"
          "Open PDF in Browser</a> <span class=\"media-card__title\">paper.pdf</span></div>"
          "<div class=\"media-card\"><a href=\"https://c.test/data.zip\">"
          "Open Attachment in Browser</a> <span class=\"media-card__title\">data.zip</span>"
          "</div>");
}

TEST_CASE("test_reader_html_enclosure_already_in_the_body_is_not_repeated", "[reader_html]") {
    ReaderHtmlOptions options;
    options.enclosures = {enclosure("https://c.test/a.mp3", "audio/mpeg")};
    const QString html =
        QString::fromStdString(prepare("<audio src='https://c.test/a.mp3'></audio>", options));
    CHECK(html.count(QLatin1String("media-card\"")) == 1);
}

TEST_CASE("test_reader_html_blocked_images_become_links", "[reader_html]") {
    ReaderHtmlOptions options;
    options.loadRemoteImages = false;
    const QString html = QString::fromStdString(
        prepare("<img src='https://c.test/a.png?x=1&amp;y=2' alt='A &lt;cat&gt;'>"
                "<img src='https://c.test/b.png'>"
                "<picture><source srcset='https://c.test/c.png 900w'><img alt='C'></picture>"
                "<video src='https://c.test/v.mp4' poster='https://c.test/p.png'></video>",
                options));
    CHECK(!html.contains(QLatin1String("src=")));
    CHECK(!html.contains(QLatin1String("<img")));
    CHECK(html.contains(QStringLiteral("[Image: A &lt;cat&gt; — Click to load]")));
    CHECK(html.contains(QStringLiteral("[Image — Click to load]")));
    CHECK(html.contains(QStringLiteral("[Image: C — Click to load]")));

    // The link leads back to the exact image.
    const QString prefix = QStringLiteral("href=\"");
    const qsizetype start = html.indexOf(prefix) + prefix.size();
    const QUrl link(html.mid(start, html.indexOf(u'"', start) - start));
    CHECK(imageFromPlaceholderLink(link) == QUrl(QStringLiteral("https://c.test/a.png?x=1&y=2")));
}

TEST_CASE("test_reader_html_shows_images_the_user_allowed", "[reader_html]") {
    ReaderHtmlOptions options;
    options.loadRemoteImages = false;
    options.allowedImages = {QUrl(QStringLiteral("https://c.test/a.png"))};
    const std::string html =
        prepare("<img src='https://c.test/a.png'><img src='https://c.test/b.png'>", options);
    CHECK(html.find("<img src=\"https://c.test/a.png\" alt=\"\">") == 0);
    CHECK(html.find("src=\"https://c.test/b.png\"") == std::string::npos);
}

TEST_CASE("test_reader_html_placeholder_links_cannot_be_forged", "[reader_html]") {
    const std::string html =
        prepare("<a href='tide-image:load?url=https%3A%2F%2Fevil.test%2F'>x</a>");
    CHECK(html == "<a rel=\"noopener noreferrer\">x</a>");
    CHECK(!imageFromPlaceholderLink(QUrl(QStringLiteral("https://c.test/?url=https://x.test/"))));
    CHECK(!imageFromPlaceholderLink(
        QUrl(QStringLiteral("tide-image:load?url=file%3A%2F%2F%2Fetc%2Fpasswd"))));
}

TEST_CASE("test_reader_html_tracking_pixels_stay_out", "[reader_html]") {
    CHECK(prepare("<img src='https://c.test/t.gif' width=1 height=1>") == "");
    CHECK(prepare("") == "");
}
