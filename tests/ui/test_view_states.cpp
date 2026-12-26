// T4.1: what each pane shows while loading, empty, failed or offline; deep links; offline reading;
// and single-key shortcuts in the list, the reader and a text field.
#include <catch2/catch_test_macros.hpp>

#include <QAbstractButton>
#include <QDateTime>
#include <QDesktopServices>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSemaphore>
#include <QStackedWidget>
#include <QTest>

#include <memory>

#include "services/article_actions.h"
#include "services/library.h"
#include "ui/app_context.h"
#include "ui/article_pane.h"
#include "ui/list/article_list_model.h"
#include "ui/list/article_list_view.h"
#include "ui/reader/article_browser.h"
#include "ui/reader_pane.h"
#include "ui/shell/feeds_list_page.h"
#include "ui/shell/main_window.h"
#include "ui/theme.h"
#include "ui/ui_test_support.h"
#include "ui/widgets/search_field.h"
#include "ui/widgets/state_view.h"

using namespace tide;
using test::addArticle;
using test::addFeed;
using test::countRows;
using test::settle;
using test::waitUntil;
using State = ui::StateView::State;

// Receives the links the app would hand to the browser, so that none is ever opened.
class ShellLinkSink : public QObject {
    Q_OBJECT

public:
    ShellLinkSink() {
        for (const char* scheme : {"https", "http", "mailto", "file"}) {
            QDesktopServices::setUrlHandler(QString::fromLatin1(scheme), this, "open");
        }
    }
    ~ShellLinkSink() override {
        for (const char* scheme : {"https", "http", "mailto", "file"}) {
            QDesktopServices::unsetUrlHandler(QString::fromLatin1(scheme));
        }
    }
    QList<QUrl> opened;

public slots:
    void open(const QUrl& url) { opened.append(url); }
};

namespace {

qint64 noonToday() {
    return QDateTime(QDate::currentDate(), QTime(12, 0)).toSecsSinceEpoch();
}

void sql(test::StorageFixture& storage, const QString& text) {
    storage.run([&](storage::StorageContext& context) {
        const QByteArray utf8 = text.toUtf8();
        storage::Statement statement(context.db, utf8, "test write");
        bool row = false;
        test::StorageFixture::check(statement.step(&row));
        return true;
    });
}

// Holds the storage thread until released, so that a view stays in its loading state.
struct StorageHold {
    explicit StorageHold(test::StorageFixture& storage)
        : gate(std::make_shared<QSemaphore>()) {
        storage.engine().submit(storage::StoragePriority::Interactive,
                                [gate = gate](storage::StorageContext&) {
                                    gate->acquire();
                                    return true;
                                });
    }
    ~StorageHold() { release(); }
    void release() {
        if (!held) return;
        held = false;
        gate->release();
    }
    std::shared_ptr<QSemaphore> gate;
    bool held = true;
};

struct World {
    test::StorageFixture storage;
    services::ArticleActions actions{storage.engine(), storage.settings()};
    services::Library library{storage.engine(), nullptr};
    ui::ThemeManager theme{storage.settings()};

    ui::AppContext context() {
        ui::AppContext context;
        context.engine = &storage.engine();
        context.settings = &storage.settings();
        context.articleActions = &actions;
        context.library = &library;
        context.theme = &theme;
        return context;
    }

    qint64 feedWithPosts(const QString& name, int posts) {
        const qint64 feed = addFeed(storage, name);
        for (int i = 0; i < posts; ++i) {
            test::ArticleSeed seed;
            seed.title = QStringLiteral("%1 post %2").arg(name).arg(i);
            seed.publishedAt = noonToday() - i * 60;
            // Long enough that the reader can page down.
            for (int line = 0; line < 60; ++line) {
                seed.html += QStringLiteral("<p>Paragraph %1 of the body.</p>").arg(line);
            }
            addArticle(storage, feed, seed);
        }
        return feed;
    }

    int number(const QString& query) {
        const QByteArray utf8 = query.toUtf8();
        return countRows(storage, utf8.constData());
    }
    bool isRead(const QString& title) {
        return number(QStringLiteral("SELECT is_read FROM article WHERE title = '%1'").arg(title))
               == 1;
    }
    bool isStarred(const QString& title) {
        return number(
                   QStringLiteral("SELECT is_starred FROM article WHERE title = '%1'").arg(title))
               == 1;
    }
};

ui::ArticleBrowser* browserOf(QWidget& widget) {
    return widget.findChild<ui::ArticleBrowser*>(QStringLiteral("reader.browser"));
}

bool readerShows(QWidget& widget, const QString& title) {
    const ui::ArticleBrowser* browser = browserOf(widget);
    return browser != nullptr && browser->isVisible()
           && browser->toPlainText().startsWith(title + u'\n');
}

ui::ArticleListModel* modelOf(ui::ArticlePane& pane) {
    return pane.findChild<ui::ArticleListModel*>();
}

bool listed(ui::ArticlePane& pane) {
    const ui::ArticleListModel* model = modelOf(pane);
    return model->state() == ui::ArticleListModel::State::Ready && !model->isEmpty();
}

QPushButton* visibleButton(QWidget& widget, const QString& text) {
    for (QPushButton* button : widget.findChildren<QPushButton*>()) {
        if (button->isVisible() && button->text() == text) return button;
    }
    return nullptr;
}

// The state view on screen inside `widget`, if any.
ui::StateView* shownState(QWidget& widget) {
    for (ui::StateView* view : widget.findChildren<ui::StateView*>()) {
        if (view->isVisible()) return view;
    }
    return nullptr;
}

bool shows(QWidget& widget, State state) {
    const ui::StateView* view = shownState(widget);
    return view != nullptr && view->state() == state;
}

}  // namespace

// ---- (b) Every pane in every state

TEST_CASE("the list pane shows loading, error with Retry, and empty with its actions",
          "[ui_shell]") {
    World world;
    ui::ArticlePane pane(world.context());
    pane.resize(320, 600);
    StorageHold hold(world.storage);
    pane.show();
    ui::ArticlePage page;
    page.scope = Scope::all();
    pane.showPage(page);

    REQUIRE(shows(pane, State::Loading));
    CHECK(shownState(pane)->title() == QStringLiteral("Loading posts..."));
    CHECK(shownState(pane)->isSpinning() == !ui::ThemeManager::reducedMotion());
    hold.release();

    REQUIRE(waitUntil([&] { return shows(pane, State::Empty); }));
    REQUIRE(waitUntil([&] { return visibleButton(pane, QStringLiteral("Add feed")) != nullptr; }));
    CHECK(visibleButton(pane, QStringLiteral("Import OPML")) != nullptr);

    world.feedWithPosts(QStringLiteral("News"), 2);
    sql(world.storage, QStringLiteral("ALTER TABLE feed RENAME TO feed_gone"));
    pane.showPage(page);
    REQUIRE(waitUntil([&] { return shows(pane, State::Error); }));
    CHECK(shownState(pane)->title() == QStringLiteral("Could not load posts"));
    QPushButton* retry = visibleButton(pane, QStringLiteral("Retry"));
    REQUIRE(retry != nullptr);

    sql(world.storage, QStringLiteral("ALTER TABLE feed_gone RENAME TO feed"));
    retry->click();
    CHECK(waitUntil([&] { return listed(pane) && shownState(pane) == nullptr; }));
    settle(world.storage);
}

TEST_CASE("the feeds page shows loading, error with Retry, and empty with its actions",
          "[ui_shell]") {
    World world;
    StorageHold hold(world.storage);
    ui::FeedsListPage page(world.context());
    page.resize(300, 500);
    page.show();

    REQUIRE(shows(page, State::Loading));
    hold.release();

    REQUIRE(waitUntil([&] { return shows(page, State::Empty); }));
    CHECK(visibleButton(page, QStringLiteral("Add feed")) != nullptr);
    CHECK(visibleButton(page, QStringLiteral("Import OPML")) != nullptr);

    sql(world.storage, QStringLiteral("ALTER TABLE tag RENAME TO tag_gone"));
    page.reload();
    REQUIRE(waitUntil([&] { return shows(page, State::Error); }));
    QPushButton* retry = visibleButton(page, QStringLiteral("Retry"));
    REQUIRE(retry != nullptr);

    sql(world.storage, QStringLiteral("ALTER TABLE tag_gone RENAME TO tag"));
    addFeed(world.storage, QStringLiteral("News"));
    retry->click();
    CHECK(waitUntil([&] {
        const auto* list = page.findChild<QListWidget*>();
        return shownState(page) == nullptr && list->isVisible() && list->count() == 1;
    }));
    settle(world.storage);
}

TEST_CASE("the reader shows empty, loading and error with Retry", "[ui_shell]") {
    World world;
    world.feedWithPosts(QStringLiteral("News"), 1);
    const qint64 id = world.number(QStringLiteral("SELECT id FROM article"));
    ui::ReaderPane reader(world.context());
    reader.resize(700, 500);
    reader.show();
    REQUIRE(shows(reader, State::Empty));
    CHECK(shownState(reader)->title() == QStringLiteral("Select a post to read"));

    {
        StorageHold hold(world.storage);
        reader.showArticle(id);
        REQUIRE(shows(reader, State::Loading));
    }
    REQUIRE(waitUntil([&] { return readerShows(reader, QStringLiteral("News post 0")); }));

    reader.clear();
    sql(world.storage, QStringLiteral("ALTER TABLE enclosure RENAME TO enclosure_gone"));
    reader.showArticle(id);
    REQUIRE(waitUntil([&] { return shows(reader, State::Error); }));
    CHECK(shownState(reader)->title() == QStringLiteral("Could not load this post"));
    QPushButton* retry = visibleButton(reader, QStringLiteral("Retry"));
    REQUIRE(retry != nullptr);

    sql(world.storage, QStringLiteral("ALTER TABLE enclosure_gone RENAME TO enclosure"));
    retry->click();
    CHECK(waitUntil([&] { return readerShows(reader, QStringLiteral("News post 0")); }));
    settle(world.storage);
}

TEST_CASE("\"Checked N min ago\" is there at launch from the stored fetch times", "[ui_shell]") {
    World world;
    world.feedWithPosts(QStringLiteral("News"), 1);
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    sql(world.storage,
        QStringLiteral("UPDATE feed SET last_fetch_at = %1").arg(now - 10 * 60 - 5));

    ui::ArticlePane pane(world.context());
    pane.resize(320, 600);
    pane.show();
    ui::ArticlePage page;
    page.scope = Scope::all();
    pane.showPage(page);
    auto* indicator = pane.findChild<QLabel*>(QStringLiteral("refreshIndicator"));
    REQUIRE(indicator != nullptr);
    CHECK(waitUntil([&] {
        return indicator->isVisible() && indicator->text() == QStringLiteral("Checked 10 min ago");
    }));
    settle(world.storage);
}

// ---- (c), (d) Deep links and offline

TEST_CASE("tide://article shows that post in the reader and brings the window forward",
          "[ui_shell]") {
    World world;
    world.feedWithPosts(QStringLiteral("News"), 3);
    const qint64 id = world.number(QStringLiteral("SELECT id FROM article WHERE title = "
                                                  "'News post 2'"));
    ui::MainWindow window(world.context());
    window.show();
    window.switchTab(ui::RailTab::Settings);
    QWidget other;
    other.show();
    other.activateWindow();
    REQUIRE(waitUntil([&] { return QApplication::activeWindow() == &other; }));

    window.openDeepLink(QStringLiteral("tide://article/%1").arg(id));

    CHECK(waitUntil([&] { return readerShows(window, QStringLiteral("News post 2")); }));
    CHECK(waitUntil([&] { return QApplication::activeWindow() == &window; }));
    settle(world.storage);
}

TEST_CASE("offline, the banner shows while search and reading keep working", "[ui_shell]") {
    World world;
    world.feedWithPosts(QStringLiteral("News"), 3);
    ui::MainWindow window(world.context());
    window.resize(1180, 760);
    window.show();
    auto* banner = window.findChild<QLabel*>(QStringLiteral("mainWindow.offlineBanner"));
    ui::ArticlePane* pane = window.activeArticlePane();
    REQUIRE(waitUntil([&] { return listed(*pane); }));

    window.setOffline(true);
    CHECK(banner->isVisible());

    auto* search = pane->findChild<ui::SearchField*>();
    REQUIRE(search->isEnabled());
    search->setText(QStringLiteral("\"post 2\""));
    QTest::keyClick(search, Qt::Key_Return);
    REQUIRE(waitUntil([&] { return listed(*pane) && modelOf(*pane)->rowCount() == 2; }));
    pane->selectNext();
    CHECK(waitUntil([&] { return readerShows(window, QStringLiteral("News post 2")); }));
    CHECK(banner->isVisible());

    window.setOffline(false);
    CHECK_FALSE(banner->isVisible());
    settle(world.storage);
}

// ---- (e) Single-key shortcuts

TEST_CASE("single-key shortcuts work in the list and the reader and not in a text field",
          "[ui_shell]") {
    World world;
    world.feedWithPosts(QStringLiteral("News"), 5);
    const ShellLinkSink links;
    ui::MainWindow window(world.context());
    window.resize(1180, 760);
    window.show();
    window.activateWindow();
    REQUIRE(waitUntil([&] { return QApplication::activeWindow() == &window; }));
    ui::ArticlePane* home = window.activeArticlePane();
    REQUIRE(waitUntil([&] { return listed(*home); }));
    auto* view = home->findChild<ui::ArticleListView*>();
    auto* search = home->findChild<ui::SearchField*>();
    const QString first = QStringLiteral("News post 0");
    const QString second = QStringLiteral("News post 1");

    const auto press = [](QWidget* target, Qt::Key key,
                          Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        // Held-down stepping opens late; two presses in a test are not a held key.
        QTest::qWait(200);
        QTest::keyClick(target, key, modifiers);
    };
    const auto scroll = [&] { return browserOf(window)->verticalScrollBar()->value(); };
    const auto contentName = [&] {
        return window.findChild<QStackedWidget*>(QStringLiteral("mainWindow.contentStack"))
            ->currentWidget()
            ->objectName();
    };

    const auto checkKeys = [&](const char* where, const std::function<QWidget*()>& focused) {
        INFO("focus in the " << where);
        const auto send = [&](Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
            QWidget* target = focused();
            target->setFocus();
            REQUIRE(target->hasFocus());
            press(target, key, modifiers);
        };

        window.openDeepLink(QStringLiteral("tide://article/%1")
                                .arg(world.number(QStringLiteral(
                                    "SELECT id FROM article WHERE title = 'News post 0'"))));
        REQUIRE(waitUntil([&] { return readerShows(window, first); }));
        view->setCurrentIndex(modelOf(*home)->index(modelOf(*home)->nextArticle(-1, 1)));

        send(Qt::Key_J);
        CHECK(waitUntil([&] { return readerShows(window, second); }));
        send(Qt::Key_K);
        CHECK(waitUntil([&] { return readerShows(window, first); }));
        settle(world.storage);

        const bool read = world.isRead(first);
        send(Qt::Key_M);
        CHECK(waitUntil([&] { return world.isRead(first) != read; }));
        const bool starred = world.isStarred(first);
        send(Qt::Key_S);
        CHECK(waitUntil([&] { return world.isStarred(first) != starred; }));
        settle(world.storage);

        REQUIRE(scroll() == 0);
        send(Qt::Key_Space);
        CHECK(waitUntil([&] { return scroll() > 0; }));
        send(Qt::Key_Space, Qt::ShiftModifier);
        CHECK(waitUntil([&] { return scroll() == 0; }));

        const qsizetype opened = links.opened.size();
        send(Qt::Key_O);
        CHECK(links.opened.size() == opened + 1);
    };
    checkKeys("list", [&] { return static_cast<QWidget*>(view); });
    checkKeys("reader", [&] { return static_cast<QWidget*>(browserOf(window)); });

    // 1 to 6 go to the smart views from either place, in the order 05 gives.
    const std::vector<std::pair<Qt::Key, Scope::Kind>> views{{Qt::Key_1, Scope::Kind::All},
                                                             {Qt::Key_2, Scope::Kind::Unread},
                                                             {Qt::Key_3, Scope::Kind::Today},
                                                             {Qt::Key_4, Scope::Kind::Starred}};
    for (QWidget* from : {static_cast<QWidget*>(view), static_cast<QWidget*>(browserOf(window))}) {
        for (const auto& [key, kind] : views) {
            from->setFocus();
            press(from, key);
            CHECK(home->page().scope.kind == kind);
            settle(world.storage);
        }
        from->setFocus();
        press(from, Qt::Key_5);
        CHECK(contentName() == QStringLiteral("mainWindow.briefingView"));
        window.switchTab(ui::RailTab::Home);
        from->setFocus();
        press(from, Qt::Key_6);
        CHECK(contentName() == QStringLiteral("mainWindow.dashboardView"));
        window.switchTab(ui::RailTab::Home);
        from->setFocus();
        press(from, Qt::Key_1);
        settle(world.storage);
    }

    // In a text field the same keys are text.
    window.openDeepLink(QStringLiteral("tide://article/%1")
                            .arg(world.number(QStringLiteral(
                                "SELECT id FROM article WHERE title = 'News post 3'"))));
    REQUIRE(waitUntil([&] { return readerShows(window, QStringLiteral("News post 3")); }));
    settle(world.storage);
    const int readBefore = world.number(QStringLiteral("SELECT SUM(is_read) FROM article"));
    const int starredBefore = world.number(QStringLiteral("SELECT SUM(is_starred) FROM article"));
    const qsizetype openedBefore = links.opened.size();
    search->setFocus();
    REQUIRE(search->hasFocus());
    for (const Qt::Key key : {Qt::Key_J, Qt::Key_K, Qt::Key_M, Qt::Key_S, Qt::Key_Space,
                              Qt::Key_O, Qt::Key_1, Qt::Key_2, Qt::Key_3, Qt::Key_4, Qt::Key_5,
                              Qt::Key_6}) {
        QTest::keyClick(search, key);
    }
    CHECK(search->text() == QStringLiteral("jkms o123456"));
    settle(world.storage);
    CHECK(readerShows(window, QStringLiteral("News post 3")));
    CHECK(world.number(QStringLiteral("SELECT SUM(is_read) FROM article")) == readBefore);
    CHECK(world.number(QStringLiteral("SELECT SUM(is_starred) FROM article")) == starredBefore);
    CHECK(links.opened.size() == openedBefore);
    CHECK(home->page().scope.kind == Scope::Kind::All);
    CHECK(contentName() != QStringLiteral("mainWindow.dashboardView"));
    settle(world.storage);
}

#include "test_view_states.moc"
