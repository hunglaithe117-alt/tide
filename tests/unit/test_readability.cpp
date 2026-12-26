#include <catch2/catch_test_macros.hpp>

#include <QElapsedTimer>
#include <QString>
#include <QUrl>

#include "core/readability_extractor.h"
#include "support/html_checks.h"

using tide::core::ReadabilityExtractor;
using tide::core::ReadabilityResult;

namespace {

const QUrl kUrl(QStringLiteral("https://news.test/2026/story.html"));

ReadabilityResult extract(const QString& html) {
    return ReadabilityExtractor::extract(html, kUrl);
}

QString paragraph(const char* marker) {
    return QStringLiteral(
               "<p>%1 is a paragraph with enough words, commas, and length to score "
               "as real article text in the page.</p>")
        .arg(QString::fromLatin1(marker));
}

QString body(int count, const char* marker = "Story") {
    return paragraph(marker).repeated(count);
}

bool contains(const ReadabilityResult& result, const char* text) {
    return result.content.sanitizedHtml.contains(QLatin1String(text));
}

}  // namespace

TEST_CASE("test_readability_picks_the_article_and_drops_page_chrome", "[readability]") {
    const ReadabilityResult result = extract(
        QStringLiteral("<html><head><title>T</title></head><body class='has-sidebar'>"
                       "<header><p>Masthead, with, many, commas, in, a, long, line.</p></header>"
                       "<nav><a href=/>Navigation entry</a></nav>"
                       "<div class='layout with-sidebar'><article class='post comments-open'>"
                       "<h2>Subhead</h2>") +
        body(4) +
        QStringLiteral(
            "<pre><code><span class='comment'>// keep me</span></code></pre>"
            "<figure><img data-src='/img/a.jpg' src='data:image/gif;base64,AA' alt='pic'>"
            "</figure><blockquote>Quoted</blockquote><table><tr><td>cell</td></tr></table>"
            "<div class='share-buttons'>Tweet this</div>"
            "<div class='adSlot'>Buy now</div>"
            "<div style='display: none'>hidden text</div><div hidden>hidden attr</div>"
            "<p class='header-download'>Class words match whole words only.</p>"
            "</article><div id='sidebar'>") +
        body(8, "Sidebar") + QStringLiteral("</div><section id=comments>") + body(8, "Comment") +
        QStringLiteral("</section></div><footer>Copyright</footer></body></html>"));
    REQUIRE(result.ok);
    for (const char* kept : {"Subhead", "Story is", "// keep me", "Quoted", "cell",
                             "https://news.test/img/a.jpg", "Class words match"}) {
        INFO(kept);
        CHECK(contains(result, kept));
    }
    for (const char* gone : {"Masthead", "Navigation", "Tweet", "Buy now", "hidden", "Sidebar",
                             "Comment is", "Copyright"}) {
        INFO(gone);
        CHECK(!contains(result, gone));
    }
}

TEST_CASE("test_readability_output_is_sanitized", "[readability]") {
    const ReadabilityResult result =
        extract(QStringLiteral("<article><div onclick=alert(1)>") + body(3) +
                QStringLiteral("<script>alert(1)</script><a href='javascript:alert(1)'>bad</a>"
                               "<img src=x onerror=alert(1)></div></article>"));
    REQUIRE(result.ok);
    CHECK(tide::test::firstUnsafeMarkup(result.content.sanitizedHtml).toStdString() == "");
    CHECK(!contains(result, "alert"));
    CHECK(contains(result, "bad"));
}

TEST_CASE("test_readability_link_density_demotes_link_lists", "[readability]") {
    QString links = QStringLiteral("<div class=index>");
    for (int i = 0; i < 20; ++i) {
        links += QStringLiteral(
                     "<p><a href='/%1'>Linked headline number, with commas, number %1, "
                     "and more text</a></p>")
                     .arg(i);
    }
    const ReadabilityResult result = extract(links + QStringLiteral("</div><div class=text>") +
                                             body(3) + QStringLiteral("</div>"));
    REQUIRE(result.ok);
    CHECK(contains(result, "Story is"));
    CHECK(!contains(result, "Linked headline"));
}

TEST_CASE("test_readability_honours_the_page_base", "[readability]") {
    const ReadabilityResult result =
        extract(QStringLiteral("<head><base href='https://cdn.test/root/'></head><main>") +
                body(2) + QStringLiteral("<img src='a.png'></main>"));
    REQUIRE(result.ok);
    CHECK(contains(result, "https://cdn.test/root/a.png"));
}

TEST_CASE("test_readability_falls_back_to_the_body", "[readability]") {
    const ReadabilityResult result = extract(QStringLiteral("<h1>Old page</h1>") + body(3));
    REQUIRE(result.ok);
    CHECK(contains(result, "Story is"));
}

TEST_CASE("test_readability_reports_pages_without_an_article", "[readability]") {
    for (const char* html : {"", "<p>short</p>",
                             "<nav><p>Only navigation, lots of it, on here"
                             " today</p></nav>",
                             "<frameset><frame src=x></frameset>"}) {
        const ReadabilityResult result = extract(QString::fromLatin1(html));
        CHECK(!result.ok);
        CHECK(!result.error.isEmpty());
        CHECK(result.content.sanitizedHtml.isEmpty());
    }
}

TEST_CASE("test_readability_improvement_guard", "[readability]") {
    CHECK(!ReadabilityExtractor::isImprovement(59, 0));
    CHECK(ReadabilityExtractor::isImprovement(60, 0));
    CHECK(ReadabilityExtractor::isImprovement(130, 100));
    CHECK(!ReadabilityExtractor::isImprovement(129, 100));
    CHECK(!ReadabilityExtractor::isImprovement(1000, 1000));
}

TEST_CASE("test_readability_survives_deep_and_wide_pages", "[readability]") {
    QElapsedTimer timer;
    timer.start();
    CHECK(extract(QStringLiteral("<div>").repeated(200) + body(5)).ok);
    // Past the nesting limit the paragraphs are lost; only a crash or a hang would be a failure.
    CHECK(!extract(QStringLiteral("<div>").repeated(200000) + body(5)).ok);
    CHECK(extract(QStringLiteral("<div class='a b c'><p>x</p></div>").repeated(50000) +
                  QStringLiteral("<article>") + body(5) + QStringLiteral("</article>"))
              .ok);
    CHECK(timer.elapsed() < 20000);
}
