// T4.4: images arrive without blocking, stale ones are ignored, only safe links open, a new theme
// or size repaints what is loaded, and attachments are listed. Images come from a local server.
#include <catch2/catch_test_macros.hpp>

#include <QBuffer>
#include <QDesktopServices>
#include <QElapsedTimer>
#include <QImage>
#include <QScrollBar>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>

#include <algorithm>

#include "net/http_fetcher.h"
#include "platform/interfaces/speech_bridge.h"
#include "services/article_actions.h"
#include "services/image_cache.h"
#include "services/tts_controller.h"
#include "support/local_http_fixture.h"
#include "ui/app_context.h"
#include "ui/reader/article_browser.h"
#include "ui/reader/article_images.h"
#include "ui/reader_pane.h"
#include "ui/theme.h"
#include "ui/ui_test_support.h"

using namespace tide;
using test::addArticle;
using test::addFeed;
using test::settle;
using test::waitUntil;

// Receives the links the app would hand to the system, so that none is ever opened.
class ReaderLinkSink : public QObject {
    Q_OBJECT

public:
    static constexpr const char* kSchemes[] = {"https", "http", "mailto", "javascript",
                                               "data",  "file", "ftp"};
    ReaderLinkSink() {
        for (const char* scheme : kSchemes) {
            QDesktopServices::setUrlHandler(QString::fromLatin1(scheme), this, "open");
        }
    }
    ~ReaderLinkSink() override {
        for (const char* scheme : kSchemes) {
            QDesktopServices::unsetUrlHandler(QString::fromLatin1(scheme));
        }
    }
    QList<QUrl> opened;

public slots:
    void open(const QUrl& url) { opened.append(url); }
};

namespace {

QByteArray png(int width, int height, const QColor& colour = Qt::red) {
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(colour);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}

struct Reader {
    test::StorageFixture storage;
    test::LocalHttpFixture http;
    net::HttpFetcher fetcher{test::fixtureOptions()};
    services::ImageCache images{fetcher, storage.settings(),
                                storage.filePath(QStringLiteral("images"))};
    services::ArticleActions actions{storage.engine(), storage.settings()};
    ui::ThemeManager theme{storage.settings()};
    std::unique_ptr<ui::ReaderPane> pane;
    qint64 feed = addFeed(storage, QStringLiteral("News"));

    explicit Reader(int width = 700, int height = 500) {
        ui::AppContext context;
        context.engine = &storage.engine();
        context.settings = &storage.settings();
        context.articleActions = &actions;
        context.imageCache = &images;
        context.theme = &theme;
        pane = std::make_unique<ui::ReaderPane>(context);
        pane->resize(width, height);
        pane->show();
    }

    qint64 post(const QString& title, const QString& html) {
        test::ArticleSeed seed;
        seed.title = title;
        seed.publishedAt = 1'700'000'000;
        seed.html = html;
        return addArticle(storage, feed, seed);
    }

    QString img(const QByteArray& path) const {
        return QStringLiteral("<p><img src=\"%1\"></p>").arg(QString::fromLatin1(http.absolute(path)));
    }

    ui::ArticleBrowser* browser() const {
        return pane->findChild<ui::ArticleBrowser*>(QStringLiteral("reader.browser"));
    }
    bool shows(const QString& title) const {
        return browser()->isVisible() && browser()->toPlainText().startsWith(title + u'\n');
    }
    bool open(qint64 id, const QString& title) {
        pane->showArticle(id);
        return waitUntil([&] { return shows(title); });
    }
    int hitsFor(const QByteArray& path) const { return http.hits(path); }
};

// The rendered links, as (address, text position).
QVector<std::pair<QString, int>> anchors(const QTextDocument& document) {
    QVector<std::pair<QString, int>> found;
    for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextCharFormat format = it.fragment().charFormat();
            if (format.isAnchor() && !format.anchorHref().isEmpty()) {
                found.append({format.anchorHref(), it.fragment().position()});
            }
        }
    }
    return found;
}

// A real click on the text at `position`.
void clickAt(QTextBrowser& browser, int position) {
    QTextCursor cursor(browser.document());
    cursor.setPosition(position + 1);
    browser.setTextCursor(cursor);
    browser.ensureCursorVisible();
    const QRect rect = browser.cursorRect(cursor);
    const QPoint point(rect.left() + 1, rect.center().y());
    REQUIRE_FALSE(browser.anchorAt(point).isEmpty());
    cursor.clearSelection();
    QTest::mouseClick(browser.viewport(), Qt::LeftButton, Qt::NoModifier, point);
}

int redPixels(const QWidget& widget) {
    const QImage image = const_cast<QWidget&>(widget).grab().toImage();
    int found = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QColor c = image.pixelColor(x, y);
            found += c.red() > 200 && c.green() < 60 && c.blue() < 60 ? 1 : 0;
        }
    }
    return found;
}

// Speaks nothing.
class SilentSpeech final : public platform::ISpeechBridge {
public:
    QVector<platform::SpeechVoice> availableVoices() const override { return {}; }
    void speak(const QString& text, const QString&, float) override {
        spoken.append(text);
        set(platform::SpeechState::Speaking);
    }
    void pause() override { set(platform::SpeechState::Paused); }
    void resume() override { set(platform::SpeechState::Speaking); }
    void stop() override { set(platform::SpeechState::Stopped); }
    platform::SpeechState state() const override { return state_; }
    QStringList spoken;

private:
    void set(platform::SpeechState state) {
        if (state == state_) return;
        state_ = state;
        emit stateChanged(state);
    }
    platform::SpeechState state_ = platform::SpeechState::Stopped;
};

}  // namespace

// ---- (a)

TEST_CASE("opening a post with 20 slow images never holds the UI thread for 50 ms",
          "[reader_view]") {
    Reader reader;
    QString html;
    for (int i = 0; i < 20; ++i) {
        const QByteArray path = "/slow" + QByteArray::number(i) + ".png";
        reader.http.route(path, test::ScriptedRoute().hangForever());
        html += reader.img(path);
    }
    const qint64 warm = reader.post(QStringLiteral("Warm up"), QStringLiteral("<p>text</p>"));
    const qint64 id = reader.post(QStringLiteral("Twenty"), html);
    REQUIRE(reader.open(warm, QStringLiteral("Warm up")));  // Fonts load once per process.
    settle(reader.storage);

    QElapsedTimer total;
    total.start();
    QElapsedTimer step;
    step.start();
    reader.pane->showArticle(id);
    double longest = step.nsecsElapsed() / 1e6;
    while (!reader.shows(QStringLiteral("Twenty")) && total.elapsed() < 5000) {
        step.restart();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
        longest = std::max(longest, step.nsecsElapsed() / 1e6);
    }

    REQUIRE(reader.shows(QStringLiteral("Twenty")));
    CHECK(reader.browser()->images().count() == 20);
    CHECK(reader.browser()->images().loadedCount() == 0);
    INFO("longest turn of the event loop: " << longest << " ms");
    CHECK(longest < 50.0 * test::kTimeScale);
    settle(reader.storage);
}

// ---- (b)

TEST_CASE("each image address is fetched once, arrives later and is painted", "[reader_view]") {
    Reader reader;
    QString html;
    for (int i = 0; i < 20; ++i) {
        const QByteArray path = "/i" + QByteArray::number(i) + ".png";
        reader.http.route(path, test::ScriptedRoute().respond(200, png(40, 30), "image/png"));
        html += reader.img(path);
    }
    html += reader.img("/i0.png");  // The same picture again.

    REQUIRE(reader.open(reader.post(QStringLiteral("Pictures"), html), QStringLiteral("Pictures")));
    const ui::ArticleImages& images = reader.browser()->images();
    CHECK(images.count() == 20);
    CHECK(images.loadedCount() == 0);  // None came with the page itself.

    CHECK(waitUntil([&] { return images.loadedCount() == 20; }));
    CHECK(images.failedCount() == 0);
    for (int i = 0; i < 20; ++i) CHECK(reader.hitsFor("/i" + QByteArray::number(i) + ".png") == 1);
    CHECK(waitUntil([&] { return redPixels(*reader.browser()) >= 40 * 30; }));
    settle(reader.storage);
}

TEST_CASE("decoded pictures stay within 32 MB and come back when scrolled to", "[reader_view]") {
    Reader reader;
    QString html;
    for (int i = 0; i < 12; ++i) {
        const QByteArray path = "/big" + QByteArray::number(i) + ".png";
        reader.http.route(path,
                          test::ScriptedRoute().respond(200, png(640, 1600), "image/png"));
        html += reader.img(path);
    }
    REQUIRE(reader.open(reader.post(QStringLiteral("Heavy"), html), QStringLiteral("Heavy")));
    const ui::ArticleImages& images = reader.browser()->images();
    REQUIRE(waitUntil([&] { return images.loadedCount() == 12; }, 20'000));
    CHECK(images.pixelByteLimit() == 32 * 1024 * 1024);
    CHECK(images.pixelBytes() <= images.pixelByteLimit());

    // Down through all of them and back: the ones dropped are decoded again from the cache.
    QScrollBar* bar = reader.browser()->verticalScrollBar();
    for (int value = 0; value <= bar->maximum(); value += bar->pageStep()) {
        bar->setValue(value);
        reader.browser()->viewport()->repaint();
        QTest::qWait(120);
        CHECK(images.pixelBytes() <= images.pixelByteLimit());
    }
    bar->setValue(bar->value() / 24);  // Within the first picture.
    CHECK(waitUntil([&] {
        return redPixels(*reader.browser()->viewport()) > 100'000;
    }, 10'000));
    for (int i = 0; i < 12; ++i) CHECK(reader.hitsFor("/big" + QByteArray::number(i) + ".png") == 1);
    settle(reader.storage);
}

// ---- (c)

TEST_CASE("an image that arrives after another post is shown leaves that post alone",
          "[reader_view]") {
    Reader reader;
    reader.http.route("/late.png",
                      test::ScriptedRoute().respond(200, png(400, 300), "image/png").delay(400));
    reader.http.route("/other.png", test::ScriptedRoute().hangForever());
    const qint64 first = reader.post(QStringLiteral("First"), reader.img("/late.png"));
    const qint64 second = reader.post(
        QStringLiteral("Second"), QStringLiteral("<p>words</p>") + reader.img("/other.png"));

    REQUIRE(reader.open(first, QStringLiteral("First")));
    REQUIRE(waitUntil([&] { return reader.hitsFor("/late.png") == 1; }));
    REQUIRE(reader.open(second, QStringLiteral("Second")));
    const QString page = reader.browser()->toHtml();
    const QSizeF size = reader.browser()->document()->size();

    // The late bytes are stored all the same: asking again answers without another request.
    REQUIRE(waitUntil([&] { return reader.images.diskBytes() > 0; }, 10'000));
    QList<QByteArray> answers;
    QObject context;
    QObject::connect(&reader.images, &services::ImageCache::imageReady, &context,
                     [&](const QUrl&, const QByteArray& bytes) { answers.append(bytes); });
    reader.images.request(reader.http.url("/late.png"), services::ImageRequest::Automatic);
    REQUIRE(waitUntil([&] { return !answers.isEmpty(); }));
    CHECK(answers.first() == png(400, 300));
    CHECK(reader.hitsFor("/late.png") == 1);
    QTest::qWait(100);  // Longer than the relayout batching.

    CHECK(reader.browser()->images().count() == 1);
    CHECK(reader.browser()->images().loadedCount() == 0);
    CHECK(reader.browser()->images().failedCount() == 0);
    CHECK(reader.browser()->toHtml() == page);
    CHECK(reader.browser()->document()->size() == size);
    settle(reader.storage);
}

// ---- (d)

TEST_CASE("javascript: and data: links are ignored, a web link opens", "[reader_view]") {
    const ReaderLinkSink links;
    Reader reader;
    const QString html = QStringLiteral(
        "<p><a href=\"javascript:alert(1)\">script link</a></p>"
        "<p><a href=\"data:text/html,<script>alert(1)</script>\">data link</a></p>"
        "<p><a href=\" JavaScript:alert(2)\">spelled oddly</a></p>"
        "<p><a href=\"https://example.com/ok\">good link</a></p>");
    REQUIRE(reader.open(reader.post(QStringLiteral("Links"), html), QStringLiteral("Links")));
    ui::ArticleBrowser& browser = *reader.browser();

    const auto found = anchors(*browser.document());
    for (const auto& [href, position] : found) {
        CHECK_FALSE(href.trimmed().startsWith(QStringLiteral("javascript:"), Qt::CaseInsensitive));
        CHECK_FALSE(href.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive));
        clickAt(browser, position);
    }
    CHECK(links.opened == QList<QUrl>{QUrl(QStringLiteral("https://example.com/ok"))});

    // The reader refuses them even if one reached the page.
    emit browser.anchorClicked(QUrl(QStringLiteral("javascript:alert(1)")));
    emit browser.anchorClicked(QUrl(QStringLiteral("data:text/html,hello")));
    emit browser.anchorClicked(QUrl(QStringLiteral("file:///etc/hosts")));
    CHECK(links.opened.size() == 1);
    settle(reader.storage);
}

// ---- (e)

TEST_CASE("a theme change repaints the post on screen without loading it again", "[reader_view]") {
    Reader reader;
    reader.storage.settings().set(QStringLiteral("reading.theme"), QStringLiteral("light"));
    const qint64 id = reader.post(QStringLiteral("Stored title"), QStringLiteral("<p>body</p>"));
    REQUIRE(reader.open(id, QStringLiteral("Stored title")));
    const QString lightSheet = reader.browser()->styleSheet();
    // Changed behind the app's back: a second load would show it.
    reader.storage.run([&](storage::StorageContext& context) {
        storage::Statement statement(context.db, "UPDATE article SET title = 'Reloaded'", "edit");
        bool row = false;
        test::StorageFixture::check(statement.step(&row));
        return true;
    });

    reader.storage.settings().set(QStringLiteral("reading.theme"), QStringLiteral("dark"));

    CHECK(reader.browser()->styleSheet() != lightSheet);
    CHECK(reader.browser()->styleSheet().contains(reader.theme.current().surface.name()));
    settle(reader.storage);
    CHECK(reader.shows(QStringLiteral("Stored title")));
}

// ---- (f)

TEST_CASE("no horizontal scrolling at font size 12 or 28 with a 720 px column", "[reader_view]") {
    for (const int width : {1100, 480}) {
        Reader reader(width, 600);
        reader.storage.settings().set(QStringLiteral("reading.max_width_px"), 720);
        reader.http.route("/wide.png",
                          test::ScriptedRoute().respond(200, png(2400, 200), "image/png"));
        const QString word(300, u'w');
        const QString html =
            QStringLiteral("<p>%1</p><p><a href=\"https://example.com/%1\">"
                           "https://example.com/%1</a></p><pre>int %1 = 0;</pre>"
                           "<table><tr><td>%1</td><td>%1</td></tr></table>"
                           "<blockquote><blockquote><p>%1</p></blockquote></blockquote>"
                           "<ul><li>%1</li></ul><h2>%1</h2>")
                .arg(word)
            + reader.img("/wide.png");
        REQUIRE(reader.open(reader.post(QStringLiteral("Wide"), html), QStringLiteral("Wide")));
        REQUIRE(waitUntil([&] { return reader.browser()->images().loadedCount() == 1; }));

        for (const int size : {12, 28}) {
            INFO("pane " << width << " px, font " << size << " px");
            reader.storage.settings().set(QStringLiteral("reading.font_size_px"), size);
            ui::ArticleBrowser& browser = *reader.browser();
            REQUIRE(browser.document()->defaultFont().pixelSize() == size);
            QTest::qWait(60);
            CHECK(browser.horizontalScrollBar()->maximum() == 0);
            CHECK(browser.document()->size().width() <= browser.viewport()->width() + 0.5);
            CHECK(browser.viewport()->width() <= 720 + 2 * 32);
        }
        settle(reader.storage);
    }
}

// ---- (g)

TEST_CASE("with remote images off nothing is fetched until a placeholder is clicked",
          "[reader_view]") {
    const ReaderLinkSink links;
    Reader reader;
    reader.storage.settings().set(QStringLiteral("reading.load_remote_images"), false);
    for (const QByteArray path : {"/one.png", "/two.png"}) {
        reader.http.route(path, test::ScriptedRoute().respond(200, png(40, 30), "image/png"));
    }
    const qint64 id = reader.post(QStringLiteral("Private"),
                                  reader.img("/one.png") + reader.img("/two.png"));
    REQUIRE(reader.open(id, QStringLiteral("Private")));
    const auto placeholders = anchors(*reader.browser()->document());
    REQUIRE(placeholders.size() == 2);
    CHECK(reader.browser()->images().count() == 0);
    QTest::qWait(300);
    CHECK(reader.http.requests().isEmpty());

    clickAt(*reader.browser(), placeholders.at(1).second);

    CHECK(waitUntil([&] { return reader.browser()->images().loadedCount() == 1; }));
    CHECK(reader.browser()->images().count() == 1);
    CHECK(reader.hitsFor("/two.png") == 1);
    QTest::qWait(300);
    CHECK(reader.hitsFor("/one.png") == 0);
    CHECK(reader.http.requests().size() == 1);
    CHECK(anchors(*reader.browser()->document()).size() == 1);
    CHECK(links.opened.isEmpty());
    settle(reader.storage);
}

// ---- (h)

TEST_CASE("attachments are listed as cards and only web addresses are offered",
          "[reader_view]") {
    const ReaderLinkSink links;
    Reader reader;
    const qint64 id = reader.post(QStringLiteral("Episode"), QStringLiteral("<p>Listen.</p>"));
    reader.storage.run([&](storage::StorageContext& context) {
        for (const char* values :
             {"'https://cdn.example/episode.mp3','audio/mpeg',1048576,'Episode one'",
              "'http://cdn.example/notes.pdf','application/pdf',2048,''",
              "'https://cdn.example/cover.png','image/png',4096,'Cover art'",
              "'javascript:alert(1)','audio/mpeg',1,'Bad script'",
              "'ftp://cdn.example/old.mp3','audio/mpeg',1,'Bad ftp'"}) {
            const QByteArray sql =
                "INSERT INTO enclosure (article_id, url, mime, byte_length, title) VALUES ("
                + QByteArray::number(id) + ", " + values + ")";
            storage::Statement statement(context.db, sql, "attach");
            bool row = false;
            test::StorageFixture::check(statement.step(&row));
        }
        return true;
    });
    REQUIRE(reader.open(id, QStringLiteral("Episode")));
    ui::ArticleBrowser& browser = *reader.browser();
    const QString text = browser.toPlainText();
    // Sound and documents are cards in the article; a picture is listed below it.
    CHECK(text.contains(QStringLiteral("Attachments")));
    CHECK(text.contains(QStringLiteral("Cover art")));
    CHECK(text.contains(QStringLiteral("Episode one")));
    CHECK(text.contains(QStringLiteral("notes.pdf")));
    CHECK_FALSE(text.contains(QStringLiteral("Bad script")));
    CHECK_FALSE(text.contains(QStringLiteral("Bad ftp")));

    const auto cards = anchors(*browser.document());
    REQUIRE(cards.size() == 3);
    for (const auto& [href, position] : cards) clickAt(browser, position);
    CHECK(links.opened
          == QList<QUrl>{QUrl(QStringLiteral("https://cdn.example/episode.mp3")),
                         QUrl(QStringLiteral("http://cdn.example/notes.pdf")),
                         QUrl(QStringLiteral("https://cdn.example/cover.png"))});
    settle(reader.storage);
}

// ---- T6.6b (c)

TEST_CASE("showing another post in the reader stops speech", "[reader_view]") {
    test::StorageFixture storage;
    SilentSpeech speech;
    services::TtsController tts(speech, storage.settings());
    const qint64 feed = addFeed(storage, QStringLiteral("News"));
    const auto post = [&](const QString& title) {
        test::ArticleSeed seed;
        seed.title = title;
        seed.publishedAt = 1'700'000'000;
        seed.text = title + QStringLiteral(" body");
        seed.html = QStringLiteral("<p>body</p>");
        return addArticle(storage, feed, seed);
    };
    const qint64 first = post(QStringLiteral("First"));
    const qint64 second = post(QStringLiteral("Second"));

    ui::AppContext context;
    context.engine = &storage.engine();
    context.settings = &storage.settings();
    context.tts = &tts;
    ui::ReaderPane pane(context);
    pane.show();
    const auto* browser = pane.findChild<ui::ArticleBrowser*>(QStringLiteral("reader.browser"));
    pane.showArticle(first);
    REQUIRE(waitUntil([&] { return browser->toPlainText().startsWith(QStringLiteral("First")); }));

    pane.toggleListen();
    REQUIRE(speech.state() == platform::SpeechState::Speaking);
    REQUIRE(tts.articleId() == first);
    // The same post again, as after it is marked read, goes on speaking.
    pane.showArticle(first);
    CHECK(speech.state() == platform::SpeechState::Speaking);

    pane.showArticle(second);
    CHECK(speech.state() == platform::SpeechState::Stopped);
    CHECK_FALSE(tts.articleId().has_value());
    CHECK(speech.spoken.size() == 1);
    settle(storage);
}

#include "test_reader_view.moc"
