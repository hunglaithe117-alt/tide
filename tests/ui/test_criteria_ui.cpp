// What the task files ask of the window and that no other test covers: notes (T5.6b d), the Dock
// badge (T5.6b e), settings and themes applied live (T5.6c a, b, f), the Simple switch and its
// shortcut (T6.4), the image size limit (T5.5 c), the selector preview (T7.3 d) and the AI kill
// switch (T7.7 g).
#include <catch2/catch_test_macros.hpp>

#include <QBuffer>
#include <QComboBox>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTextBlock>
#include <QTextBrowser>

#include "core/settings_schema.h"
#include "net/http_fetcher.h"
#include "platform/interfaces/dock_badge_bridge.h"
#include "platform/interfaces/keychain_bridge.h"
#include "services/ai_service.h"
#include "services/article_actions.h"
#include "services/content_extractor.h"
#include "services/library.h"
#include "services/sources/source_adapter.h"
#include "services/sources/source_registry.h"
#include "support/local_http_fixture.h"
#include "ui/dialogs/add_feed_dialog.h"
#include "ui/reader/article_images.h"
#include "ui/reader_pane.h"
#include "ui/settings/settings_page.h"
#include "ui/shell/main_window.h"
#include "ui/theme.h"
#include "ui/widgets/app_style.h"
#include "ui_test_support.h"

namespace tide {
namespace {

using test::addArticle;
using test::addFeed;
using test::countRows;
using test::settle;
using test::waitUntil;

class Keychain final : public platform::IKeychainBridge {
public:
    bool setSecret(const QString&, const QString&, QString*) override { return true; }
    std::optional<QString> getSecret(const QString&, QString*) const override {
        return std::nullopt;
    }
    bool deleteSecret(const QString&, QString*) override { return true; }
};

class DockBadge final : public platform::IDockBadgeBridge {
public:
    void setUnreadCount(int count) override { shown = count; }
    int shown = -1;
};

struct World {
    test::StorageFixture storage;
    net::HttpFetcher fetcher{test::fixtureOptions()};
    Keychain keychain;
    DockBadge badge;
    services::ArticleActions actions{storage.engine(), storage.settings()};
    services::Library library{storage.engine(), nullptr};
    services::ContentExtractor extractor{storage.engine(), fetcher, storage.settings()};
    services::AiService ai{storage.engine(), fetcher, storage.settings(), keychain};
    ui::ThemeManager theme{storage.settings()};
    qint64 feedId = addFeed(storage, QStringLiteral("Feed"));

    ui::AppContext context() {
        ui::AppContext context;
        context.engine = &storage.engine();
        context.settings = &storage.settings();
        context.fetcher = &fetcher;
        context.articleActions = &actions;
        context.library = &library;
        context.extractor = &extractor;
        context.ai = &ai;
        context.keychain = &keychain;
        context.dockBadge = &badge;
        context.theme = &theme;
        return context;
    }

    qint64 add(const QString& title, const QString& html = {}) {
        test::ArticleSeed seed;
        seed.title = title;
        seed.publishedAt = 1'798'000'000;
        seed.html = html;
        return addArticle(storage, feedId, seed, true);
    }

    void set(const QString& key, const QVariant& value) {
        REQUIRE(storage.settings().set(key, value));
    }

    QString text(const QString& sql) {
        return storage.run([&](storage::StorageContext& context) {
            storage::Statement statement(context.db, sql.toUtf8().constData(), "text");
            bool row = false;
            test::StorageFixture::check(statement.step(&row));
            return row ? statement.text(0) : QString();
        });
    }
};

template <typename T>
T* child(const QWidget& parent, const char* name) {
    T* found = parent.findChild<T*>(QLatin1String(name));
    INFO(name);
    REQUIRE(found != nullptr);
    return found;
}

QTextBrowser* open(ui::MainWindow& window, qint64 articleId, const QString& expected) {
    window.readerPane()->showArticle(articleId);
    auto* browser = child<QTextBrowser>(*window.readerPane(), "reader.browser");
    const bool shown = waitUntil([&] { return browser->toPlainText().contains(expected); });
    INFO(expected.toStdString() << " not in: " << browser->toPlainText().toStdString());
    REQUIRE(shown);
    return browser;
}

}  // namespace

TEST_CASE("an article image is decoded at 1600 pixels at most", "[criteria_ui]") {
    const auto png = [](int width, int height) {
        QImage image(width, height, QImage::Format_RGB32);
        image.fill(Qt::darkGreen);
        QByteArray bytes;
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        return bytes;
    };
    const auto wide = ui::decodeArticleImage(png(4000, 3000));
    CHECK(wide.image.size() == QSize(1600, 1200));
    CHECK(wide.fullSize == QSize(4000, 3000));
    CHECK(ui::decodeArticleImage(png(3000, 4000)).image.size() == QSize(1200, 1600));
    CHECK(ui::decodeArticleImage(png(300, 200)).image.size() == QSize(300, 200));
}

TEST_CASE("a note saves itself after a pause, is searchable and is still there later",
          "[criteria_ui]") {
    World world;
    const qint64 first = world.add(QStringLiteral("First"));
    const qint64 second = world.add(QStringLiteral("Second"));
    const auto noteOf = [&](qint64 id) {
        return world.text(QStringLiteral("SELECT note FROM article WHERE id=%1").arg(id));
    };
    const QString typed = QStringLiteral("zebra crossing ") + QString(185, QLatin1Char('n'));
    REQUIRE(typed.size() == 200);
    {
        ui::MainWindow window(world.context());
        window.show();
        open(window, first, QStringLiteral("First"));
        window.readerPane()->toggleNotes();
        auto* editor = child<QWidget>(*window.readerPane(), "reader.notes")
                           ->findChild<QPlainTextEdit*>();
        REQUIRE(editor != nullptr);

        QTest::keyClicks(editor, typed);
        settle(world.storage);
        CHECK(noteOf(first).isEmpty());  // Not on every keystroke...
        REQUIRE(waitUntil([&] { return noteOf(first) == typed; }));  // ...but after a pause.

        // Leaving the article saves what the pause has not yet.
        QTest::keyClicks(editor, QStringLiteral(" tail"));
        open(window, second, QStringLiteral("Second"));
        settle(world.storage);
        CHECK(noteOf(first) == typed + QStringLiteral(" tail"));
        CHECK(noteOf(second).isEmpty());

        // So does closing the window.
        open(window, first, QStringLiteral("First"));
        REQUIRE(waitUntil([&] { return editor->toPlainText().endsWith(u"tail"); }));
        editor->moveCursor(QTextCursor::End);
        QTest::keyClicks(editor, QStringLiteral(" walrus"));
    }
    settle(world.storage);

    // A second engine on the same file is what the next start of the app reads.
    storage::StorageEngine later(world.storage.filePath(QStringLiteral("tide.db")));
    REQUIRE_FALSE(later.start());
    auto found = later.submit(storage::StoragePriority::Interactive,
                              [](storage::StorageContext& context) {
        storage::Statement statement(
            context.db,
            "SELECT a.note FROM article_fts JOIN article a ON a.id = article_fts.rowid "
            "WHERE article_fts MATCH 'note:zebra'",
            "search");
        bool row = false;
        test::StorageFixture::check(statement.step(&row));
        return row ? statement.text(0) : QString();
    });
    found.waitForFinished();
    CHECK(found.result() == typed + QStringLiteral(" tail walrus"));
    later.close();
}

// A note or a read mark is saved moments after the reader moved on; the change it announces is for
// the post being left.
TEST_CASE("a change to the post being left does not take the reader back to it",
          "[criteria_ui]") {
    World world;
    const qint64 first = world.add(QStringLiteral("First"));
    const qint64 second = world.add(QStringLiteral("Second"));
    ui::MainWindow window(world.context());
    window.show();
    QTextBrowser* browser = open(window, first, QStringLiteral("First"));
    settle(world.storage);

    world.actions.toggleRead(first);
    window.readerPane()->showArticle(second);
    settle(world.storage);
    QTest::qWait(50);
    CHECK(browser->toPlainText().contains(QStringLiteral("Second")));
    settle(world.storage);
}

TEST_CASE("the Dock badge shows the unread count, or nothing when switched off",
          "[criteria_ui]") {
    World world;
    const qint64 first = world.add(QStringLiteral("One"));
    world.add(QStringLiteral("Two"));
    ui::MainWindow window(world.context());
    window.show();
    REQUIRE(waitUntil([&] { return world.badge.shown == 2; }));
    world.add(QStringLiteral("Three"));
    REQUIRE(waitUntil([&] { return world.badge.shown == 3; }));

    world.set(QStringLiteral("notifications.dock_badge"), false);
    REQUIRE(waitUntil([&] { return world.badge.shown == 0; }));
    world.set(QStringLiteral("notifications.dock_badge"), true);
    REQUIRE(waitUntil([&] { return world.badge.shown == 3; }));

    world.actions.toggleRead(first);
    CHECK(waitUntil([&] { return world.badge.shown == 2; }));
    settle(world.storage);
}

TEST_CASE("a remapped shortcut applies, survives a restart and cannot take a used key",
          "[criteria_ui]") {
    World world;
    const QString command = QStringLiteral("toggle_extract");
    const QString key = core::SettingsSchema::shortcutKey(command);
    const QString taken =
        world.storage.settings()
            .value(core::SettingsSchema::shortcutKey(QStringLiteral("notes_drawer")))
            .toString();
    REQUIRE_FALSE(taken.isEmpty());

    ui::MainWindow window(world.context());
    ui::SettingsPage page(world.context());
    page.openSection(QStringLiteral("shortcuts"));
    auto* edit = child<QKeySequenceEdit>(page, "shortcut.toggle_extract");
    const auto enter = [&](const QString& sequence) {
        edit->setKeySequence(QKeySequence(sequence));
        emit edit->editingFinished();
    };
    const auto bound = [](const ui::MainWindow& in) {
        auto* action = in.findChild<QAction*>(QStringLiteral("cmd.toggle_extract"));
        REQUIRE(action != nullptr);
        return action->shortcut();
    };

    enter(QStringLiteral("Ctrl+Shift+Y"));
    CHECK(world.storage.settings().value(key).toString() == QStringLiteral("Ctrl+Shift+Y"));
    CHECK(waitUntil([&] { return bound(window) == QKeySequence(QStringLiteral("Ctrl+Shift+Y")); }));

    enter(taken);
    CHECK(world.storage.settings().value(key).toString() == QStringLiteral("Ctrl+Shift+Y"));
    CHECK(edit->keySequence() == QKeySequence(QStringLiteral("Ctrl+Shift+Y")));
    bool explained = false;
    for (const QLabel* label : page.findChildren<QLabel*>()) {
        explained |= label->text().contains(QStringLiteral("already assigned to Notes drawer"));
    }
    CHECK(explained);

    // The next start reads the database afresh.
    settle(world.storage);
    services::SettingsStore reloaded(world.storage.engine());
    reloaded.load();
    ui::AppContext context = world.context();
    context.settings = &reloaded;
    ui::MainWindow restarted(context);
    CHECK(bound(restarted) == QKeySequence(QStringLiteral("Ctrl+Shift+Y")));
    settle(world.storage);
}

TEST_CASE("reading settings restyle the open article", "[criteria_ui]") {
    World world;
    const qint64 id = world.add(QStringLiteral("Styled"), QStringLiteral("<p>Body text</p>"));
    ui::MainWindow window(world.context());
    window.resize(1900, 900);
    window.show();
    QTextBrowser* browser = open(window, id, QStringLiteral("Body text"));
    const auto lineHeight = [&] {
        for (QTextBlock block = browser->document()->begin(); block.isValid();
             block = block.next()) {
            if (block.text() == QStringLiteral("Body text")) {
                return block.blockFormat().lineHeight();
            }
        }
        return 0.0;
    };

    world.set(QStringLiteral("reading.font_size_px"), 22);
    CHECK(waitUntil([&] { return browser->document()->defaultFont().pixelSize() == 22; }));
    world.set(QStringLiteral("reading.font_family"), QStringLiteral("Courier New"));
    CHECK(waitUntil([&] {
        return browser->document()->defaultFont().family() == QStringLiteral("Courier New");
    }));

    world.set(QStringLiteral("reading.line_height"), 1.2);
    REQUIRE(waitUntil([&] { return lineHeight() > 0; }));
    const double tight = lineHeight();
    world.set(QStringLiteral("reading.line_height"), 2.0);
    CHECK(waitUntil([&] { return lineHeight() > tight * 1.5; }));

    world.set(QStringLiteral("reading.max_width_px"), 560);
    REQUIRE(waitUntil([&] { return browser->viewport()->width() < 700; }));
    const int narrow = browser->viewport()->width();
    world.set(QStringLiteral("reading.max_width_px"), 900);
    CHECK(waitUntil([&] { return browser->viewport()->width() == narrow + 340; }));
    settle(world.storage);
}

TEST_CASE("a theme change restyles the window and the open article at once", "[criteria_ui]") {
    const QPalette paletteBefore = QApplication::palette();
    {
        World world;
        const qint64 id = world.add(QStringLiteral("Themed"));
        ui::followAppStyle(world.theme);  // As the app does at start.
        ui::MainWindow window(world.context());
        window.show();
        QTextBrowser* browser = open(window, id, QStringLiteral("Themed"));

        QStringList surfaces;
        for (const char* name : {"dark", "sepia", "light"}) {
            world.set(QStringLiteral("reading.theme"), QString::fromLatin1(name));
            REQUIRE(waitUntil([&] { return world.theme.current().name == QLatin1String(name); }));
            const QString surface = world.theme.current().surface.name();
            surfaces.append(surface);
            CHECK(QApplication::palette().color(QPalette::Window).name() == surface);
            CHECK(qApp->styleSheet().contains(world.theme.current().border.name()));
            CHECK(browser->styleSheet().contains(QStringLiteral("background: ") + surface));
        }
        surfaces.removeDuplicates();
        CHECK(surfaces.size() == 3);
        settle(world.storage);
    }
    qApp->setStyleSheet({});
    QApplication::setPalette(paletteBefore);
}

TEST_CASE("the Simple switch and its shortcut swap in the extracted text", "[criteria_ui]") {
    World world;
    test::LocalHttpFixture site;
    QByteArray html = "<html><head><title>T</title></head><body><article>";
    for (int i = 0; i < 12; ++i) {
        html += "<p>Full sentence number " + QByteArray::number(i) +
                " carries, with commas, enough ordinary words to count.</p>";
    }
    site.route("/full", test::ScriptedRoute().respond(200, html + "</article></body></html>",
                                                      "text/html; charset=utf-8"));
    const qint64 id = world.add(QStringLiteral("Teaser"), QStringLiteral("<p>Only a teaser</p>"));
    const qint64 gone = world.add(QStringLiteral("Gone"), QStringLiteral("<p>Another teaser</p>"));
    for (const auto& pair : {std::pair{id, "/full"}, std::pair{gone, "/missing"}}) {
        const qint64 article = pair.first;
        const char* const path = pair.second;
        world.storage.run([&](storage::StorageContext& context) {
            const QByteArray sql = QStringLiteral("UPDATE article SET url='%1' WHERE id=%2")
                                       .arg(site.url(path).toString())
                                       .arg(article)
                                       .toUtf8();
            storage::Statement statement(context.db, sql.constData(), "url");
            bool row = false;
            test::StorageFixture::check(statement.step(&row));
            return true;
        });
    }

    ui::MainWindow window(world.context());
    window.show();
    window.activateWindow();
    REQUIRE(QTest::qWaitForWindowActive(&window));
    QTextBrowser* browser = open(window, id, QStringLiteral("Only a teaser"));
    auto* simple = child<QAbstractButton>(*window.readerPane(), "reader.simpleSwitch");
    const auto showsFull = [&] {
        return browser->toPlainText().contains(QStringLiteral("Full sentence number 11"));
    };
    const auto showsTeaser = [&] {
        return browser->toPlainText().contains(QStringLiteral("Only a teaser"));
    };

    simple->click();
    REQUIRE(waitUntil(showsFull, 10'000));
    CHECK(simple->isChecked());
    simple->click();
    CHECK(waitUntil(showsTeaser));
    CHECK_FALSE(simple->isChecked());
    QTest::keyClick(browser, Qt::Key_E);
    CHECK(waitUntil(showsFull));
    QTest::keyClick(browser, Qt::Key_E);
    CHECK(waitUntil(showsTeaser));
    CHECK(site.hits("/full") == 1);  // Kept, not fetched again.

    open(window, gone, QStringLiteral("Another teaser"));
    simple->click();
    REQUIRE(waitUntil([&] { return site.hits("/missing") > 0 && !simple->isChecked(); }, 10'000));
    CHECK(browser->toPlainText().contains(QStringLiteral("Another teaser")));
    settle(world.storage);
}

TEST_CASE("with AI off the window offers no AI action", "[criteria_ui]") {
    World world;
    const qint64 id = world.add(QStringLiteral("Plain"));
    ui::MainWindow window(world.context());
    window.show();
    open(window, id, QStringLiteral("Plain"));
    auto* button = child<QAbstractButton>(*window.readerPane(), "reader.aiButton");
    auto* panel = child<QWidget>(*window.readerPane(), "reader.aiPanel");
    const auto aiActions = [&] {
        QStringList found;
        for (const QAction* action : window.findChildren<QAction*>()) {
            const QString label = action->text();
            if (label.contains(u"Summar") || label.contains(u"Translat")) found.append(label);
        }
        return found;
    };

    CHECK(button->isHidden());
    CHECK_FALSE(button->isEnabled());
    CHECK(panel->isHidden());
    CHECK(aiActions().isEmpty());

    // The same window with AI on does offer them, so the checks above can fail.
    world.set(QStringLiteral("ai.enabled"), true);
    REQUIRE(waitUntil([&] { return button->isVisible() && button->isEnabled(); }));
    QStringList offered;
    QTimer::singleShot(0, &window, [&] {
        if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) {
            for (const QAction* action : menu->actions()) offered.append(action->text());
            menu->actions().constFirst()->trigger();  // Summarize: opens the panel.
            menu->close();
        }
    });
    button->click();
    REQUIRE(waitUntil([&] { return !offered.isEmpty(); }));
    CHECK(offered == QStringList{QStringLiteral("Summarize"), QStringLiteral("Translate")});
    REQUIRE(waitUntil([&] { return !panel->isHidden(); }));

    world.set(QStringLiteral("ai.enabled"), false);
    CHECK(waitUntil([&] { return panel->isHidden() && button->isHidden(); }));
    settle(world.storage);
}

TEST_CASE("the selector preview lists the rows the adapter would fetch", "[criteria_ui]") {
    World world;
    test::LocalHttpFixture server;
    QByteArray page = "<html><body>";
    for (int i = 1; i <= 7; ++i) {
        const QByteArray n = QByteArray::number(i);
        page += "<div class=\"post\"><h2>Row " + n + "</h2><a href=\"/row-" + n +
                "\">read</a></div>";
    }
    server.route("/news", test::ScriptedRoute().respond(200, page + "</body></html>",
                                                        "text/html"));
    services::SourceRegistry sources(world.fetcher, &world.keychain);
    ui::AppContext context = world.context();
    context.sources = &sources;

    services::ISourceAdapter* adapter = sources.adapterForKind(SourceKind::HtmlScrape);
    REQUIRE(adapter != nullptr);
    auto resolving = adapter->resolve(
        {{QStringLiteral("url"), server.url("/news").toString()},
         {QStringLiteral("item"), QStringLiteral(".post")}});
    REQUIRE(waitUntil([&] { return resolving.isFinished(); }, 10'000));
    const auto fetched = resolving.result();
    REQUIRE(fetched.ok());
    REQUIRE(fetched.preview.items.size() == 7);

    ui::AddFeedDialog dialog(context);
    dialog.setActiveTab(1);
    auto* kinds = child<QComboBox>(dialog, "add_feed.adapter");
    kinds->setCurrentIndex(kinds->findData(QStringLiteral("html_scrape")));
    dialog.show();
    child<QLineEdit>(dialog, "source.field.url")->setText(server.url("/news").toString());
    child<QLineEdit>(dialog, "source.field.item")->setText(QStringLiteral(".post"));
    child<QPushButton>(dialog, "source.preview")->click();
    auto* rows = child<QListWidget>(dialog, "source.preview_list");
    REQUIRE(waitUntil([&] { return rows->count() > 0; }, 10'000));

    REQUIRE(rows->count() == 5);
    for (int i = 0; i < 5; ++i) {
        const ParsedItem& item = fetched.preview.items.at(i);
        CHECK(rows->item(i)->text() == item.title + u'\n' + item.url.toDisplayString());
    }
    CHECK(countRows(world.storage, "SELECT count(*) FROM article") == 0);
}

}  // namespace tide
