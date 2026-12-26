// The sanitizer is the boundary between untrusted feed HTML and everything the app stores, so
// these tests cover hostile input first and formatting second.
#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QStringList>
#include <QUrl>

#include <algorithm>
#include <iterator>

#include "core/html_sanitizer.h"
#include "support/html_checks.h"
#include "support/sanitizer.h"

using tide::core::HtmlSanitizer;
using tide::core::SanitizeResult;
using tide::test::firstUnsafeMarkup;

namespace {

const QUrl kBase(QStringLiteral("https://example.com/articles/post.html"));

SanitizeResult sanitize(const QString& html) {
    return HtmlSanitizer::sanitize(html, kBase);
}

std::string clean(const char* html) {
    return sanitize(QString::fromUtf8(html)).sanitizedHtml.toStdString();
}

std::string plain(const char* html) {
    return sanitize(QString::fromUtf8(html)).plainText.toStdString();
}

// Everything that must hold for any input whatsoever.
void checkInvariants(const QString& input) {
    const SanitizeResult once = sanitize(input);
    const SanitizeResult twice = sanitize(once.sanitizedHtml);
    INFO("input: " << input.left(2000).toStdString());
    CHECK(firstUnsafeMarkup(once.sanitizedHtml).toStdString() == "");
    CHECK(twice.sanitizedHtml.toStdString() == once.sanitizedHtml.toStdString());
    CHECK(twice.plainText.toStdString() == once.plainText.toStdString());
    CHECK(twice.imageUrls == once.imageUrls);
    CHECK(once.excerpt.size() <= 240);
    CHECK(!once.plainText.contains(QLatin1String("\n\n\n")));
    CHECK(!once.plainText.contains(QLatin1String("  ")));
}

QString readFile(const QString& path) {
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly));
    return QString::fromUtf8(file.readAll());
}

// Compares with the golden file, or writes the actual output when TIDE_CORPUS_OUT is set
// (tests/tools/regen_corpus.sh).
void checkGolden(const QString& name, const QString& actual) {
    const QString outDir = qEnvironmentVariable("TIDE_CORPUS_OUT");
    if (!outDir.isEmpty()) {
        QFile out(outDir + u'/' + name);
        REQUIRE(out.open(QIODevice::WriteOnly));
        out.write(actual.toUtf8());
        return;
    }
    INFO(name.toStdString());
    CHECK(actual.toStdString() ==
          readFile(QStringLiteral(TIDE_SOURCE_DIR "/tests/corpus/html/") + name).toStdString());
}

QStringList corpusNames() {
    QStringList names;
    const QDir dir(QStringLiteral(TIDE_SOURCE_DIR "/tests/corpus/html"));
    for (const QString& file : dir.entryList({QStringLiteral("*.html")}, QDir::Files)) {
        if (!file.endsWith(QLatin1String(".expected.html"))) {
            names.append(QFileInfo(file).completeBaseName());
        }
    }
    return names;
}

}  // namespace

TEST_CASE("test_html_sanitizer_corpus_matches_the_golden_twins", "[html_sanitizer]") {
    const QStringList names = corpusNames();
    REQUIRE(names.size() >= 15);
    QElapsedTimer timer;
    qint64 spent = 0;
    for (const QString& name : names) {
        const QString input =
            readFile(QStringLiteral(TIDE_SOURCE_DIR "/tests/corpus/html/%1.html").arg(name));
        timer.start();
        const SanitizeResult result = sanitize(input);
        spent += timer.nsecsElapsed();
        checkGolden(name + QStringLiteral(".expected.html"), result.sanitizedHtml);
        checkGolden(name + QStringLiteral(".expected.txt"), result.plainText);
        checkInvariants(input);
    }
    CHECK(spent < 200 * 1000 * 1000);
}

TEST_CASE("test_html_sanitizer_drops_script_vectors", "[html_sanitizer]") {
    CHECK(clean("<script>alert(1)</script>") == "");
    CHECK(clean("<img src=x onerror=alert(1)>") == "<img src=\"https://example.com/articles/x\">");
    CHECK(clean("<svg onload=alert(1)>") == "");
    CHECK(clean("<iframe src=\"https://evil\"></iframe>") == "");
    CHECK(clean("<style>body{display:none}</style>") == "");
    const std::string split = clean("<scr<script>ipt>alert(1)</scr</script>ipt>");
    CHECK(split.find('<') == std::string::npos);
}

TEST_CASE("test_html_sanitizer_drops_obfuscated_schemes_and_keeps_the_text", "[html_sanitizer]") {
    const char* const hrefs[] = {"javascript:alert(1)",
                                 "  JaVaScRiPt&#58;alert(1)",
                                 "java&#x09;script:alert(1)",
                                 "java&NewLine;script:x",
                                 "&#1;javascript:alert(1)",
                                 "&#x6A;avascript:alert(1)",
                                 "javascript&colon;alert(1)",
                                 "vbscript:x",
                                 "file:///etc/passwd",
                                 "data:text/html,<script>",
                                 "blob:https://x/1",
                                 "http:",
                                 "https://",
                                 "http:///path",
                                 "mailto:",
                                 "ftp://example.com/x",
                                 "tide://open"};
    for (const char* href : hrefs) {
        INFO(href);
        const std::string html = std::string("<a href=\"") + href + "\">t</a>";
        CHECK(clean(html.c_str()) == "<a rel=\"noopener noreferrer\">t</a>");
    }
}

TEST_CASE("test_html_sanitizer_allows_mailto_only_on_links", "[html_sanitizer]") {
    CHECK(clean("<a href=\"mailto:a@example.com\">m</a>") ==
          "<a href=\"mailto:a@example.com\" rel=\"noopener noreferrer\">m</a>");
    CHECK(clean("<img src=\"mailto:a@example.com\">") == "");
}

TEST_CASE("test_html_sanitizer_relative_urls_need_a_base", "[html_sanitizer]") {
    const QString html = QStringLiteral("<a href=\"/x\">t</a><img src=\"/y.png\">");
    CHECK(HtmlSanitizer::sanitize(html, QUrl()).sanitizedHtml.toStdString() ==
          "<a rel=\"noopener noreferrer\">t</a>");
    CHECK(HtmlSanitizer::sanitize(html, QUrl(QStringLiteral("file:///tmp/a.html")))
              .sanitizedHtml.toStdString() == "<a rel=\"noopener noreferrer\">t</a>");
}

TEST_CASE("test_html_sanitizer_drops_urls_beyond_the_length_limit", "[html_sanitizer]") {
    const QString longUrl = QStringLiteral("https://example.com/") + QString(9000, u'a');
    CHECK(sanitize(QStringLiteral("<img src=\"%1\">").arg(longUrl)).sanitizedHtml.isEmpty());
}

TEST_CASE("test_html_sanitizer_escapes_once", "[html_sanitizer]") {
    CHECK(clean("&amp;lt;script&amp;gt;") == "&amp;lt;script&amp;gt;");
    CHECK(clean("&lt;script&gt;") == "&lt;script&gt;");
    CHECK(clean("<img src=\"a.png\" alt=\"&quot;&gt;&lt;script&gt;'\">") ==
          "<img src=\"https://example.com/articles/a.png\" "
          "alt=\"&quot;&gt;&lt;script&gt;&#39;\">");
    CHECK(plain("Tom &amp; Jerry &lt;3") == "Tom & Jerry <3");
}

TEST_CASE("test_html_sanitizer_unclosed_tag_in_noscript_does_not_swallow_the_article",
          "[html_sanitizer]") {
    CHECK(clean("<p>a</p><noscript><p>Enable scripts</noscript><p>b</p>") == "<p>a</p><p>b</p>");
}

TEST_CASE("test_html_sanitizer_image_dimensions", "[html_sanitizer]") {
    const std::string image = "<img src=\"https://example.com/articles/a.png\"";
    CHECK(clean("<img src=a.png width=1 height=1>") == "");
    CHECK(clean("<img src=a.png width=1 height=2>") == image + " width=\"1\" height=\"2\">");
    CHECK(clean("<img src=a.png width=999999>") == image + ">");
    CHECK(clean("<img src=a.png height=0>") == image + ">");
    CHECK(clean("<img src=a.png width=-3>") == image + ">");
    CHECK(clean("<img src=a.png width=4096 height=4097>") == image + " width=\"4096\">");
    CHECK(clean("<img src=a.png width=99999999999999999999>") == image + ">");
    CHECK(clean("<img src=a.png width=50%>") == image + ">");
}

TEST_CASE("test_html_sanitizer_srcset_descriptors", "[html_sanitizer]") {
    CHECK(clean("<img srcset='https://c.test/a.png 1x, https://c.test/b.png 2x'>") ==
          "<img srcset=\"https://c.test/a.png, https://c.test/b.png 2x\">");
    CHECK(clean("<img srcset='https://c.test/a,b.png 320w,https://c.test/c.png 640w'>") ==
          "<img srcset=\"https://c.test/a,b.png 320w, https://c.test/c.png 640w\">");
    CHECK(clean("<img srcset='data:image/png;base64,AAAA 1x, javascript:alert(1) 2x'>") == "");
    CHECK(clean("<img srcset='https://c.test/a.png -1x, https://c.test/b.png 0w, ,,'>") == "");
}

TEST_CASE("test_html_sanitizer_image_urls_are_absolute_and_unique", "[html_sanitizer]") {
    const SanitizeResult result = sanitize(QStringLiteral(
        "<img src=a.png><img src=a.png><img src=p.gif width=1 height=1>"
        "<img srcset='b.png 400w, c.png 1000w'><img src='data:image/png;base64,AA'>"));
    CHECK(result.imageUrls ==
          QVector<QUrl>{QUrl(QStringLiteral("https://example.com/articles/a.png")),
                        QUrl(QStringLiteral("https://example.com/articles/c.png"))});
}

TEST_CASE("test_html_sanitizer_plain_text_separates_blocks", "[html_sanitizer]") {
    CHECK(plain("<p>a</p><p>b</p>") == "a\n\nb");
    CHECK(plain("<ul><li>a</li><li>b</li></ul>") == "a\nb");
    CHECK(plain("a<br>b") == "a\nb");
    CHECK(plain("<table><tr><td>a</td><td>b</td></tr><tr><td>c</td></tr></table>") == "a b\nc");
    CHECK(plain("<section>a</section><section>b</section>") == "a\nb");
    CHECK(plain("a <b> b</b>&nbsp; c") == "a b c");
    CHECK(plain("<p></p><br><br><br><br>x<br><br><br><br><p>y") == "x\n\ny");
    CHECK(plain("co&shy;op") == "coop");
}

TEST_CASE("test_html_sanitizer_excerpt_ends_on_a_word", "[html_sanitizer]") {
    QString words;
    for (int i = 0; i < 100; ++i) words += QStringLiteral("word%1 ").arg(i);
    const SanitizeResult result = sanitize(QStringLiteral("<p>%1</p><p>end</p>").arg(words));
    CHECK(result.excerpt.size() <= 240);
    CHECK(result.excerpt.size() > 230);
    CHECK(words.startsWith(result.excerpt + u' '));
    CHECK(result.wordCount == 101);

    CHECK(sanitize(QStringLiteral("<p>a</p><p>b</p>")).excerpt.toStdString() == "a b");

    // One endless word: cut hard, but never through a surrogate pair.
    const SanitizeResult emoji = sanitize(u'x' + QStringLiteral("😀").repeated(300));
    CHECK(emoji.excerpt.size() == 239);
    CHECK(emoji.excerpt.back().isLowSurrogate());
}

TEST_CASE("test_html_sanitizer_word_count", "[html_sanitizer]") {
    CHECK(sanitize(QString()).wordCount == 0);
    CHECK(sanitize(QStringLiteral("one, two - three's")).wordCount == 3);
    CHECK(sanitize(QStringLiteral("Hôm nay trời đẹp")).wordCount == 4);
    CHECK(sanitize(QStringLiteral("日本語 test")).wordCount == 4);
}

TEST_CASE("test_html_sanitizer_empty_and_odd_input", "[html_sanitizer]") {
    CHECK(sanitize(QString()).sanitizedHtml.isEmpty());
    for (const char* html :
         {"<", "<!", "<!--", "<a", "<a href=", "</", "&", "&#", "&#x110000;", "<![CDATA[", "<?",
          "<p", "<table><td", "</p></br>", "<plaintext><b>"}) {
        checkInvariants(QString::fromUtf8(html));
    }
    checkInvariants(QStringLiteral("a") + QChar(u'\0') + QStringLiteral("<b\0>") + QChar(0xD800) +
                    QStringLiteral("</b>&#13;&#13;\r\n&#0;"));
    checkInvariants(QStringLiteral("<img src=a alt='&#1;'><img alt='&#2;'><a title='&#3;'>x"));
    checkInvariants(QStringLiteral("a\fb&#11;c&#12;d<pre>e&#13;f\fg</pre>\u0085h"));
    checkInvariants(QStringLiteral("<pre>&#13;&#10;x</pre><pre>\r\n\r\nx</pre>"));
}

TEST_CASE("test_html_sanitizer_survives_hostile_nesting", "[html_sanitizer]") {
    constexpr int kDepth = 200000;
    const auto run = [](const QString& input) {
        QElapsedTimer timer;
        timer.start();
        const SanitizeResult result = sanitize(input);
        INFO(input.left(40).toStdString() << " took ms " << timer.elapsed());
        CHECK(timer.elapsed() < 10000 * tide::test::kTimeScale);
        CHECK(firstUnsafeMarkup(result.sanitizedHtml).toStdString() == "");
        const QString again = sanitize(result.sanitizedHtml).sanitizedHtml;
        // Compared as a bool: Catch2 would print both megabyte strings.
        const bool stable = again == result.sanitizedHtml;
        CHECK(stable);
        return result;
    };

    for (const char* tag : {"<div>", "<b>", "<a href=x>", "<table><tr><td>", "<ul><li>", "<svg>",
                            "<span>", "<blockquote>", "<foo>", "<section>", "<select>",
                            "<table><caption>", "<svg><title>", "<button>", "<template>"}) {
        const SanitizeResult result =
            run(QString::fromLatin1(tag).repeated(kDepth) + QStringLiteral("deep<p>end"));
        (void)result;
    }
    CHECK(run(QStringLiteral("<div>").repeated(kDepth) + QStringLiteral("deep")).plainText ==
          QLatin1String("deep"));

    // A script behind the depth limit must not turn into text.
    CHECK(run(QStringLiteral("<div>").repeated(kDepth) +
              QStringLiteral("<script>alert(1)</script>ok"))
              .plainText == QLatin1String("ok"));

    QString formatting;
    for (int i = 0; i < 2000; ++i) formatting += QStringLiteral("<b x%1>").arg(i);
    run(formatting + QStringLiteral("<p>x").repeated(kDepth));

    QString attributes = QStringLiteral("<img src=a.png");
    for (int i = 0; i < kDepth; ++i) attributes += QStringLiteral(" a%1=1").arg(i);
    run(attributes + u'>');
    QString names;
    for (int i = 0; i < kDepth; ++i) names += QStringLiteral("<x%1></x%1>").arg(i);
    run(names);
    run(QStringLiteral("<body a=1 b=2>").repeated(kDepth));
    run(QStringLiteral("</p>").repeated(kDepth));
    run(QStringLiteral("<b><p></b>").repeated(kDepth / 4));
}

TEST_CASE("test_html_sanitizer_truncates_oversized_input", "[html_sanitizer]") {
    const QString text = QStringLiteral("word &amp; ").repeated(1200000);
    const SanitizeResult result = sanitize(text);
    const bool stable = sanitize(result.sanitizedHtml).sanitizedHtml == result.sanitizedHtml;
    CHECK(stable);
    CHECK(result.sanitizedHtml.size() <= 10 * 1024 * 1024);
    CHECK(result.truncated);
    CHECK(result.plainText.startsWith(QLatin1String("word & word")));
    CHECK(!sanitize(QStringLiteral("<p>x")).truncated);
}

TEST_CASE("test_html_sanitizer_random_markup_is_safe_and_idempotent", "[html_sanitizer]") {
    // Tags that change how an HTML parser places what follows, mixed with obfuscation pieces.
    static const char* const kPieces[] = {"<p>",
                                          "</p>",
                                          "<div>",
                                          "</div>",
                                          "<a href='/x'>",
                                          "</a>",
                                          "<b>",
                                          "</b>",
                                          "<i>",
                                          "</i>",
                                          "<em>",
                                          "<code>",
                                          "</code>",
                                          "<table>",
                                          "</table>",
                                          "<tr>",
                                          "<td>",
                                          "</td>",
                                          "<th>",
                                          "<tbody>",
                                          "<thead>",
                                          "<caption>",
                                          "</caption>",
                                          "<colgroup>",
                                          "<col>",
                                          "<ul>",
                                          "</ul>",
                                          "<li>",
                                          "</li>",
                                          "<ol>",
                                          "<dl>",
                                          "<dt>",
                                          "<dd>",
                                          "</dl>",
                                          "<h1>",
                                          "</h1>",
                                          "<h2>",
                                          "<pre>",
                                          "</pre>",
                                          "<pre>\n",
                                          "\n",
                                          " ",
                                          "\t",
                                          "\r",
                                          "&#13;",
                                          "&#10;",
                                          "<marquee>",
                                          "</marquee>",
                                          "<object>",
                                          "</object>",
                                          "<button>",
                                          "</button>",
                                          "<svg>",
                                          "</svg>",
                                          "<math>",
                                          "<mtext>",
                                          "<mi>",
                                          "</math>",
                                          "<foreignObject>",
                                          "<style>",
                                          "</style>",
                                          "<script>",
                                          "</script>",
                                          "<title>",
                                          "</title>",
                                          "<textarea>",
                                          "</textarea>",
                                          "<template>",
                                          "</template>",
                                          "<noscript>",
                                          "</noscript>",
                                          "<select>",
                                          "<option>",
                                          "</select>",
                                          "<form>",
                                          "</form>",
                                          "<input>",
                                          "<br>",
                                          "</br>",
                                          "<hr>",
                                          "<img src=a>",
                                          "<image src=b>",
                                          "<img srcset='a 1x, b 2x'>",
                                          "<picture>",
                                          "</picture>",
                                          "<video>",
                                          "</video>",
                                          "<audio src=a>",
                                          "<source src=c>",
                                          "<section>",
                                          "</section>",
                                          "<article>",
                                          "<center>",
                                          "</center>",
                                          "<foo>",
                                          "</foo>",
                                          "<nobr>",
                                          "<font>",
                                          "</font>",
                                          "<ruby>",
                                          "<rt>",
                                          "<listing>\n",
                                          "<xmp>",
                                          "</xmp>",
                                          "<frameset>",
                                          "<frame>",
                                          "<body>",
                                          "</body>",
                                          "</html>",
                                          "<html>",
                                          "<head>",
                                          "</head>",
                                          "<!--",
                                          "-->",
                                          "<!doctype>",
                                          "<![CDATA[",
                                          "]]>",
                                          "<",
                                          ">",
                                          "\"",
                                          "'",
                                          "&",
                                          "&lt;",
                                          "&amp;lt;",
                                          "x",
                                          "text",
                                          "&nbsp;",
                                          "=",
                                          "<iframe>",
                                          "</iframe>",
                                          "<figure>",
                                          "</figure>",
                                          "<figcaption>",
                                          "<blockquote>",
                                          "</blockquote>",
                                          "<sup>",
                                          "</sup>",
                                          "<span onclick=x>",
                                          "</span>",
                                          "<a href='&#106;avascript:x'>",
                                          "<annotation-xml encoding='text/html'>",
                                          "<noembed>",
                                          "<address>",
                                          "<menu>",
                                          "<hr/>",
                                          "<u>",
                                          "</u>",
                                          "<s>",
                                          "<strong>",
                                          "</strong>",
                                          "</table></table>"};
    QRandomGenerator random(20261225);
    int failures = 0;
    for (int round = 0; round < 30000 && failures < 3; ++round) {
        QString input;
        const int length = random.bounded(1, 40);
        for (int i = 0; i < length; ++i) {
            input +=
                QString::fromLatin1(kPieces[random.bounded(static_cast<int>(std::size(kPieces)))]);
        }
        const SanitizeResult once = sanitize(input);
        const SanitizeResult twice = sanitize(once.sanitizedHtml);
        const QString unsafe = firstUnsafeMarkup(once.sanitizedHtml);
        if (!unsafe.isEmpty() || once.sanitizedHtml != twice.sanitizedHtml ||
            once.plainText != twice.plainText) {
            ++failures;
            CAPTURE(input.toStdString(), unsafe.toStdString());
            CHECK(twice.sanitizedHtml.toStdString() == once.sanitizedHtml.toStdString());
            CHECK(twice.plainText.toStdString() == once.plainText.toStdString());
            CHECK(unsafe.isEmpty());
        }
    }
    CHECK(failures == 0);
}
