// Behaviour found missing by the plan audit: window placement, refreshing the feed in view, the
// empty list, search order and feedback, coming back to where one was, saved search actions, deep
// links, feed diagnostics, source forms, rule match counts, keyboard order and contrast.
#include "core/ready_future.h"
#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QComboBox>
#include <QDialog>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QSplitter>
#include <QTest>
#include <QToolButton>
#include <QVBoxLayout>

#include "net/http_fetcher.h"
#include "platform/interfaces/keychain_bridge.h"
#include "services/article_actions.h"
#include "services/fetch_scheduler.h"
#include "services/ingest_pipeline.h"
#include "services/library.h"
#include "services/sources/source_registry.h"
#include "storage/repositories/rule_repository.h"
#include "storage/repositories/saved_search_repository.h"
#include "storage/storage_engine.h"
#include "support/local_http_fixture.h"
#include "ui/app_context.h"
#include "ui/article_pane.h"
#include "ui/dialogs/add_feed_dialog.h"
#include "ui/dialogs/feed_diagnostics_dialog.h"
#include "ui/list/article_list_model.h"
#include "ui/list/article_list_view.h"
#include "ui/reader_pane.h"
#include "ui/rules/rules_editor.h"
#include "ui/shell/discover_page.h"
#include "ui/shell/feeds_list_page.h"
#include "ui/shell/main_window.h"
#include "ui/theme.h"
#include "ui/ui_test_support.h"
#include "ui/widgets/accessibility.h"
#include "ui/widgets/search_field.h"
#include "ui/widgets/state_view.h"
#include "ui/widgets/tab_strip.h"

using namespace tide;
using test::clickButton;
using test::countRows;
using test::onNextDialog;
using test::settle;
using test::waitUntil;

namespace {

using Model = ui::ArticleListModel;

struct World {
    test::StorageFixture storage;
    services::ArticleActions actions{storage.engine(), storage.settings()};
    services::Library library{storage.engine(), nullptr};

    ui::AppContext context() {
        ui::AppContext context;
        context.engine = &storage.engine();
        context.settings = &storage.settings();
        context.articleActions = &actions;
        context.library = &library;
        return context;
    }

    // A feed with `count` posts, the first the newest.
    qint64 feedWithPosts(const QString& name, int count) {
        const qint64 feed = test::addFeed(storage, name);
        for (int i = 0; i < count; ++i) {
            test::addArticle(storage, feed,
                             {QStringLiteral("%1 post %2").arg(name).arg(i), 1'700'000'000 - i * 60});
        }
        return feed;
    }
};

struct Pane {
    ui::ArticlePane pane;

    explicit Pane(const ui::AppContext& context, const Scope& scope = Scope::all()) : pane(context) {
        pane.resize(360, 600);
        pane.show();
        ui::ArticlePage page;
        page.scope = scope;
        pane.showPage(page);
    }

    ui::ArticleListView* view() { return pane.findChild<ui::ArticleListView*>(); }
    Model* model() { return static_cast<Model*>(view()->model()); }
    ui::StateView* state() { return pane.findChild<ui::StateView*>(); }
    ui::SearchField* search() { return pane.findChild<ui::SearchField*>(); }

    bool ready() {
        return waitUntil([&] { return model()->state() == Model::State::Ready; });
    }
    void type(const QString& text) {
        search()->setText(text);
        QTest::keyClick(search(), Qt::Key_Return);
    }
    // The article under the pinned heading.
    qint64 topArticle() {
        for (int y = 30; y < view()->viewport()->height(); y += 4) {
            const QModelIndex index = view()->indexAt(QPoint(5, y));
            if (const ui::ArticleRow* row = model()->articleAt(index.row())) return row->item.id;
        }
        return 0;
    }
    void scrollTo(int value) {
        QTest::qWait(20);
        view()->verticalScrollBar()->setValue(value);
    }
};

QAction* menuAction(QMenu& menu, const QString& name) {
    for (QAction* action : menu.actions()) {
        if (action->objectName() == name) return action;
    }
    return nullptr;
}

struct NoIngest final : services::IFeedIngestor {
    QFuture<services::IngestOutcome> ingest(services::IngestJob) override {
        return core::makeReadyFuture(services::IngestOutcome{});
    }
};

class MemoryKeychain final : public platform::IKeychainBridge {
public:
    bool setSecret(const QString&, const QString&, QString*) override { return true; }
    std::optional<QString> getSecret(const QString&, QString*) const override {
        return std::nullopt;
    }
    bool deleteSecret(const QString&, QString*) override { return true; }
};

const char* kPage =
    "<html><body>"
    "<div class=\"post\"><h2>First row</h2><a href=\"/one\">read</a></div>"
    "<div class=\"post\"><h2>Second row</h2><a href=\"/two\">read</a></div>"
    "</body></html>";

}  // namespace

// ---- Window placement

TEST_CASE("the window's size and the list's width come back", "[audit_ui]") {
    QSettings().remove(QStringLiteral("window"));
    World world;
    QSize size;
    QList<int> widths;
    {
        ui::MainWindow window(world.context());
        window.resize(780, 560);
        window.show();
        auto* splitter = window.findChild<QSplitter*>(QStringLiteral("mainWindow.splitter"));
        splitter->setSizes({380, 340});
        QTest::qWait(20);
        size = window.size();
        widths = splitter->sizes();
        settle(world.storage);
    }
    {
        ui::MainWindow window(world.context());
        window.show();
        QTest::qWait(20);
        auto* splitter = window.findChild<QSplitter*>(QStringLiteral("mainWindow.splitter"));
        CHECK(window.size() == size);
        CHECK(splitter->sizes() == widths);
        settle(world.storage);
    }
    QSettings().remove(QStringLiteral("window"));
}

// ---- Refresh

TEST_CASE("refresh current fetches only the feed in view", "[audit_ui]") {
    World world;
    const qint64 first = world.feedWithPosts(QStringLiteral("First"), 40);
    const qint64 second = world.feedWithPosts(QStringLiteral("Second"), 1);
    NoIngest ingestor;
    net::HttpFetcher fetcher;
    QVector<qint64> fetched;
    services::SchedulerOptions options;
    options.transport = [&](const Feed& feed, const net::FetchRequest&) {
        fetched.append(feed.id);
        return core::makeReadyFuture(net::FetchResult{});
    };
    services::FetchScheduler scheduler(world.storage.engine(), fetcher, world.storage.settings(),
                                       ingestor, nullptr, options);
    ui::AppContext context = world.context();
    context.scheduler = &scheduler;
    ui::MainWindow window(context);
    window.show();

    QAction* refresh = nullptr;
    for (QAction* action : window.findChildren<QAction*>()) {
        if (action->text() == QLatin1String("Refresh Current Feed")) refresh = action;
    }
    REQUIRE(refresh != nullptr);

    window.openDeepLink(QStringLiteral("tide://feed/%1").arg(first));
    auto* view = window.activeArticlePane()->findChild<ui::ArticleListView*>();
    auto* model = static_cast<Model*>(view->model());
    REQUIRE(waitUntil([&] { return model->state() == Model::State::Ready && !model->isEmpty(); }));
    QTest::qWait(20);
    view->verticalScrollBar()->setValue(view->verticalScrollBar()->maximum() / 2);
    const int scrolled = view->verticalScrollBar()->value();
    REQUIRE(scrolled > 0);

    refresh->trigger();
    REQUIRE(waitUntil([&] { return !fetched.isEmpty(); }));
    settle(world.storage);
    CHECK(fetched == QVector<qint64>{first});
    CHECK(view->verticalScrollBar()->value() == scrolled);
    // A post the refresh brings in does not move what is being read.
    const QModelIndex read = view->indexAt(QPoint(5, view->viewport()->height() / 2));
    const ui::ArticleRow* row = model->articleAt(read.row());
    REQUIRE(row != nullptr);
    const qint64 reading = row->item.id;
    const int offset = view->visualRect(read).top();
    test::addArticle(world.storage, first, {QStringLiteral("arrived"), 1'800'000'000}, true);
    REQUIRE(waitUntil([&] { return model->rowOf(model->articleAt(model->nextArticle(-1, 1))
                                                     ->item.id) >= 0
                                   && model->articleAt(model->nextArticle(-1, 1))->item.title
                                          == QLatin1String("arrived"); }));
    CHECK(view->visualRect(model->index(model->rowOf(reading))).top() == offset);

    // With no feed in view it is every feed.
    fetched.clear();
    window.switchTab(ui::RailTab::Home);
    refresh->trigger();
    CHECK(waitUntil([&] { return fetched.contains(first) && fetched.contains(second); }));
    settle(world.storage);
}

// ---- Empty list

TEST_CASE("an empty list without subscriptions offers to add or import them", "[audit_ui]") {
    World world;
    Pane p(world.context());
    REQUIRE(p.ready());
    QSignalSpy add(&p.pane, &ui::ArticlePane::addFeedRequested);
    QSignalSpy import(&p.pane, &ui::ArticlePane::importOpmlRequested);
    QPushButton* addButton = nullptr;
    QPushButton* importButton = nullptr;
    REQUIRE(waitUntil([&] {
        for (QPushButton* button : p.state()->findChildren<QPushButton*>()) {
            if (button->text() == QLatin1String("Add feed")) addButton = button;
            if (button->text() == QLatin1String("Import OPML")) importButton = button;
        }
        return addButton != nullptr && importButton != nullptr && addButton->isVisible();
    }));
    addButton->click();
    importButton->click();
    CHECK(add.count() == 1);
    CHECK(import.count() == 1);
    settle(world.storage);
}

// ---- Search order

TEST_CASE("a search can be ordered by relevance or by date as chosen", "[audit_ui]") {
    World world;
    world.feedWithPosts(QStringLiteral("Rust"), 3);
    Pane p(world.context());
    REQUIRE(p.ready());

    {
        const auto menu = p.pane.buildOptionsMenu();
        CHECK_FALSE(menuAction(*menu, QStringLiteral("sort.relevance"))->isEnabled());
        CHECK(menuAction(*menu, QStringLiteral("sort.newest"))->isChecked());
    }
    p.type(QStringLiteral("post"));
    REQUIRE(p.ready());
    CHECK(p.model()->query().sort == SortOrder::RelevanceAsc);
    {
        const auto menu = p.pane.buildOptionsMenu();
        QAction* relevance = menuAction(*menu, QStringLiteral("sort.relevance"));
        CHECK(relevance->isEnabled());
        CHECK(relevance->isChecked());
        CHECK(relevance->text().contains(QStringLiteral("newest")));
        menuAction(*menu, QStringLiteral("sort.oldest"))->trigger();
    }
    CHECK(p.model()->query().sort == SortOrder::PublishedAsc);

    // The chosen order holds for the next search.
    p.type(QStringLiteral("rust"));
    CHECK(p.model()->query().sort == SortOrder::PublishedAsc);
    {
        const auto menu = p.pane.buildOptionsMenu();
        menuAction(*menu, QStringLiteral("sort.relevance"))->trigger();
    }
    CHECK(p.model()->query().sort == SortOrder::RelevanceAsc);
    settle(world.storage);
}

// ---- What a search was read as

TEST_CASE("a search naming something unknown or ambiguous matches nothing and says why",
          "[audit_ui]") {
    World world;
    world.feedWithPosts(QStringLiteral("Daily North"), 2);
    world.feedWithPosts(QStringLiteral("Daily South"), 2);
    Pane p(world.context());
    REQUIRE(p.ready());

    p.type(QStringLiteral("feed:Gone post"));
    REQUIRE(waitUntil([&] { return p.state()->detail().contains(QStringLiteral("Gone")); }));
    CHECK(p.model()->rowCount() == 0);
    CHECK(p.state()->title() == QStringLiteral("No matching posts"));
    p.pane.markAllRead();
    settle(world.storage);
    CHECK(countRows(world.storage, "SELECT count(*) FROM article WHERE is_read = 1") == 0);

    p.type(QStringLiteral("feed:Daily"));
    REQUIRE(waitUntil([&] { return p.state()->detail().contains(QStringLiteral("Daily South")); }));
    CHECK(p.state()->detail().contains(QStringLiteral("more than one feed")));
    CHECK(p.model()->rowCount() == 0);

    // The same for a saved search whose feed is gone.
    p.type(QString());
    ui::ArticlePage page;
    page.scope = Scope::search(QStringLiteral("feed:Vanished"));
    p.pane.showPage(page);
    REQUIRE(waitUntil([&] { return p.state()->detail().contains(QStringLiteral("Vanished")); }));
    CHECK(p.model()->rowCount() == 0);
    settle(world.storage);
}

TEST_CASE("an empty search result shows how the query was read", "[audit_ui]") {
    World world;
    world.feedWithPosts(QStringLiteral("News"), 2);
    Pane p(world.context());
    REQUIRE(p.ready());

    p.type(QStringLiteral("zebra -post is:unread feed:News"));
    REQUIRE(waitUntil([&] { return p.state()->detail().contains(QStringLiteral("zebra")); }));
    const QString read = p.state()->detail();
    CHECK(read.contains(QStringLiteral("Searched for:")));
    CHECK(read.contains(QStringLiteral("without \u201cpost\u201d")));
    CHECK(read.contains(QStringLiteral("unread")));
    CHECK(read.contains(QStringLiteral("in feed \u201cNews\u201d")));
    settle(world.storage);
}

// ---- Coming back to where one was

TEST_CASE("leaving a search returns to where the list was", "[audit_ui]") {
    World world;
    world.feedWithPosts(QStringLiteral("Long"), 320);
    Pane p(world.context());
    REQUIRE(p.ready());
    // Far enough down that a second page has to be loaded again.
    while (p.model()->rowCount() < 300) {
        const int before = p.model()->rowCount();
        p.model()->fetchMore({});
        REQUIRE(waitUntil([&] { return p.model()->rowCount() > before; }));
    }
    const int target = p.model()->rowCount() - 60;
    QTest::qWait(20);
    p.view()->scrollTo(p.model()->index(target), QAbstractItemView::PositionAtTop);
    const qint64 top = p.topArticle();
    const int scroll = p.view()->verticalScrollBar()->value();
    REQUIRE(top != 0);

    p.type(QStringLiteral("post"));
    REQUIRE(p.ready());
    CHECK(p.view()->verticalScrollBar()->value() == 0);

    QTest::keyClick(p.search(), Qt::Key_Escape);
    REQUIRE(waitUntil([&] { return p.topArticle() == top && !p.view()->isReturning(); }));
    CHECK(p.view()->verticalScrollBar()->value() == scroll);
    settle(world.storage);
}

TEST_CASE("changing duplicate collapsing keeps the reader's place", "[audit_ui]") {
    World world;
    world.feedWithPosts(QStringLiteral("Long"), 80);
    REQUIRE(world.storage.settings().set(QStringLiteral("reading.collapse_duplicates"), false));
    Pane p(world.context());
    REQUIRE(p.ready());
    p.scrollTo(900);
    const qint64 top = p.topArticle();
    REQUIRE(top != 0);
    const int scroll = p.view()->verticalScrollBar()->value();

    REQUIRE(world.storage.settings().set(QStringLiteral("reading.collapse_duplicates"), true));
    REQUIRE(p.model()->query().collapseDuplicates);
    REQUIRE(waitUntil([&] { return p.ready() && !p.view()->isReturning(); }));
    CHECK(p.topArticle() == top);
    CHECK(p.view()->verticalScrollBar()->value() == scroll);

    // The window changes nothing while collapsing is off, and must not move the list either.
    REQUIRE(world.storage.settings().set(QStringLiteral("reading.duplicate_window_hours"), 24));
    REQUIRE(waitUntil([&] { return p.ready() && !p.view()->isReturning(); }));
    CHECK(p.topArticle() == top);
    settle(world.storage);
}

// ---- Saved searches

TEST_CASE("a saved search can be renamed and deleted from its menu", "[audit_ui]") {
    World world;
    const qint64 id = world.storage.run([](storage::StorageContext& context) {
        storage::SavedSearch search;
        search.name = QStringLiteral("Rust");
        search.query = QStringLiteral("rust");
        qint64 newId = 0;
        test::StorageFixture::check(
            storage::SavedSearchRepository(context.db).insert(search, &newId));
        return newId;
    });
    Q_UNUSED(id);
    ui::FeedsListPage page(world.context());
    page.resize(300, 500);
    page.show();
    page.findChild<ui::TabStrip*>()->setCurrentIndex(1);
    auto* list = page.findChild<QListWidget*>();
    const auto item = [&](const QString& name) -> QListWidgetItem* {
        const auto found = list->findItems(name, Qt::MatchExactly);
        return found.isEmpty() ? nullptr : found.first();
    };
    REQUIRE(waitUntil([&] { return item(QStringLiteral("Rust")) != nullptr; }));

    {
        const auto menu = page.buildContextMenu(item(QStringLiteral("Rust")));
        QAction* rename = menuAction(*menu, QStringLiteral("savedSearch.rename"));
        REQUIRE(rename != nullptr);
        const auto seen = onNextDialog([](QWidget* dialog) {
            auto* input = qobject_cast<QInputDialog*>(dialog);
            input->setTextValue(QStringLiteral("Crates"));
            input->accept();
        });
        rename->trigger();
        CHECK(*seen);
    }
    CHECK(waitUntil([&] { return item(QStringLiteral("Crates")) != nullptr; }));
    CHECK(countRows(world.storage,
                    "SELECT count(*) FROM saved_search WHERE name = 'Crates' AND query = 'rust'")
          == 1);

    {
        const auto menu = page.buildContextMenu(item(QStringLiteral("Crates")));
        QAction* remove = menuAction(*menu, QStringLiteral("savedSearch.delete"));
        REQUIRE(remove != nullptr);
        const auto seen =
            onNextDialog([](QWidget* dialog) { clickButton(dialog, QStringLiteral("Delete")); });
        remove->trigger();
        CHECK(*seen);
    }
    CHECK(waitUntil([&] { return item(QStringLiteral("Crates")) == nullptr; }));
    CHECK(countRows(world.storage, "SELECT count(*) FROM saved_search") == 0);
    settle(world.storage);
}

TEST_CASE("a link to a saved search opens it", "[audit_ui]") {
    World world;
    world.storage.run([](storage::StorageContext& context) {
        storage::SavedSearch search;
        search.name = QStringLiteral("C++ news #1");
        search.query = QStringLiteral("cpp");
        qint64 newId = 0;
        test::StorageFixture::check(
            storage::SavedSearchRepository(context.db).insert(search, &newId));
        return true;
    });
    ui::MainWindow window(world.context());
    window.show();
    for (const QString& link : {QStringLiteral("tide://search/C++ news #1"),
                                QStringLiteral("tide://search/C%2B%2B%20news%20%231")}) {
        window.switchTab(ui::RailTab::Home);
        window.openDeepLink(link);
        CHECK(waitUntil([&] {
            return window.activeArticlePane()->page().title == QLatin1String("C++ news #1");
        }));
        CHECK(window.activeArticlePane()->page().scope.searchQuery == QLatin1String("cpp"));
    }
    settle(world.storage);
}

// ---- Feed diagnostics

namespace {

struct Collision {
    World world;
    qint64 moved = 0;
    qint64 owner = 0;

    Collision() {
        moved = test::addFeed(world.storage, QStringLiteral("Old address"));
        owner = test::addFeed(world.storage, QStringLiteral("New address"));
        test::addArticle(world.storage, moved, {QStringLiteral("shared"), 2000});
        test::addArticle(world.storage, moved, {QStringLiteral("only old"), 1000});
        test::addArticle(world.storage, owner, {QStringLiteral("shared"), 2000});
        const Feed target = world.storage.feed(owner);
        redirect(target.url, target.urlKey);
    }

    void redirect(const QString& url, const QString& key) {
        world.storage.run([&](storage::StorageContext& context) {
            qint64 conflict = 0;
            test::StorageFixture::check(storage::FeedRepository(context.db)
                                            .applyPermanentRedirect(moved, url, key, 3000,
                                                                    &conflict));
            return true;
        });
    }
};

QPushButton* shownButton(QWidget& dialog, const char* name) {
    auto* button = dialog.findChild<QPushButton*>(QLatin1String(name));
    return button != nullptr && button->isVisibleTo(&dialog) ? button : nullptr;
}

}  // namespace

TEST_CASE("a redirect collision is kept and can be merged later", "[audit_ui]") {
    Collision c;
    c.world.storage.run([&](storage::StorageContext& context) {
        storage::Statement star(context.db,
                                "UPDATE article SET is_starred = 1 WHERE feed_id = ?1", "star");
        test::StorageFixture::check(star.bind(1, c.moved));
        bool row = false;
        test::StorageFixture::check(star.step(&row));
        return true;
    });
    ui::FeedDiagnosticsDialog dialog(c.moved, c.world.context());
    dialog.show();
    REQUIRE(waitUntil([&] { return shownButton(dialog, "feed_diag.merge") != nullptr; }));

    const auto seen =
        onNextDialog([](QWidget* box) { clickButton(box, QStringLiteral("Yes")); });
    shownButton(dialog, "feed_diag.merge")->click();
    CHECK(*seen);
    REQUIRE(waitUntil([&] { return !dialog.isVisible(); }));
    settle(c.world.storage);
    CHECK(countRows(c.world.storage, "SELECT count(*) FROM feed") == 1);
    CHECK(countRows(c.world.storage, "SELECT count(*) FROM article") == 2);
    CHECK(countRows(c.world.storage, "SELECT count(*) FROM article WHERE is_starred = 1") == 2);
}

TEST_CASE("a redirect collision can be resolved by removing the feed", "[audit_ui]") {
    Collision c;
    ui::FeedDiagnosticsDialog dialog(c.moved, c.world.context());
    dialog.show();
    REQUIRE(waitUntil([&] { return shownButton(dialog, "feed_diag.remove") != nullptr; }));
    const auto seen =
        onNextDialog([](QWidget* box) { clickButton(box, QStringLiteral("Unsubscribe")); });
    shownButton(dialog, "feed_diag.remove")->click();
    CHECK(*seen);
    REQUIRE(waitUntil([&] { return !dialog.isVisible(); }));
    settle(c.world.storage);
    CHECK(countRows(c.world.storage, "SELECT count(*) FROM feed") == 1);
    CHECK(countRows(c.world.storage, "SELECT count(*) FROM feed_redirect_conflict") == 0);
}

TEST_CASE("a redirect collision is forgotten when it stops being true", "[audit_ui]") {
    Collision c;
    const auto conflicts = [&] {
        return countRows(c.world.storage, "SELECT count(*) FROM feed_redirect_conflict");
    };
    CHECK(conflicts() == 1);
    c.redirect(QStringLiteral("https://elsewhere.example/rss"),
               QStringLiteral("https://elsewhere.example/rss"));
    CHECK(conflicts() == 0);
}

TEST_CASE("diagnostics show slow rules and the source's settings without secrets", "[audit_ui]") {
    World world;
    Feed feed;
    feed.title = QStringLiteral("Scraped");
    feed.url = QStringLiteral("https://user:hunter2@site.example/news?token=abc123");
    feed.sourceKind = SourceKind::HtmlScrape;
    feed.sourceConfigJson = QStringLiteral(
        "{\"item\":\".post\",\"apiToken\":\"abc123\","
        "\"next\":\"https://site.example/p?key=abc123\"}");
    const qint64 id = world.storage.addFeed(feed);

    ui::IngestActivity activity;
    activity.recordSlowRule(41, 250);
    ui::AppContext context = world.context();
    context.activity = &activity;
    ui::FeedDiagnosticsDialog dialog(id, context);
    dialog.show();
    REQUIRE(waitUntil([&] { return dialog.slowRuleWarningCount() == 1; }));
    // One more while the window is open.
    activity.recordSlowRule(42, 300);
    CHECK(waitUntil([&] { return dialog.slowRuleWarningCount() == 2; }));

    QString shown;
    for (const QLabel* label : dialog.findChildren<QLabel*>()) shown += label->text() + u'\n';
    CHECK(shown.contains(QStringLiteral("item: .post")));
    CHECK(shown.contains(QStringLiteral("250 ms")));
    CHECK_FALSE(shown.contains(QStringLiteral("abc123")));
    CHECK_FALSE(shown.contains(QStringLiteral("hunter2")));
    settle(world.storage);
}

TEST_CASE("Test now reads the source once and stores nothing", "[audit_ui]") {
    World world;
    test::LocalHttpFixture server;
    test::ScriptedRoute route;
    route.respond(200,
                  "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>T</title>"
                  "<item><title>Fresh item</title><guid>1</guid></item></channel></rss>");
    server.route("/feed", route);
    Feed feed;
    feed.title = QStringLiteral("Local");
    feed.url = server.url("/feed").toString();
    const qint64 id = world.storage.addFeed(feed);

    net::HttpFetcher fetcher(test::fixtureOptions());
    ui::AppContext context = world.context();
    context.fetcher = &fetcher;
    ui::FeedDiagnosticsDialog dialog(id, context);
    dialog.show();
    auto* button = dialog.findChild<QPushButton*>(QStringLiteral("feed_diag.test_now"));
    REQUIRE(button != nullptr);
    REQUIRE(waitUntil([&] { return button->isEnabled(); }));
    button->click();
    auto* result = dialog.findChild<QLabel*>(QStringLiteral("feed_diag.test_result"));
    REQUIRE(waitUntil([&] { return result->text().contains(QStringLiteral("Fresh item")); }, 10000));
    CHECK(result->text().startsWith(QStringLiteral("Test passed")));
    CHECK(countRows(world.storage, "SELECT count(*) FROM article") == 0);
    CHECK(server.hits("/feed") == 1);
    settle(world.storage);
}

TEST_CASE("the main window keeps what the pipeline reports about rules", "[audit_ui]") {
    World world;
    services::IngestPipeline pipeline(world.storage.engine(), nullptr);
    ui::AppContext context = world.context();
    context.ingest = &pipeline;
    ui::MainWindow window(context);
    auto* activity = window.findChild<ui::IngestActivity*>();
    REQUIRE(activity != nullptr);
    emit pipeline.rulesMatched(1, {{7, 2}});
    emit pipeline.rulesMatched(2, {{7, 3}});
    emit pipeline.ruleSlow(7, 90);
    CHECK(activity->matches(7) == 5);
    CHECK(activity->slowRules().value(7) == 90);
    settle(world.storage);
}

TEST_CASE("the rules editor shows how often each rule matched", "[audit_ui]") {
    World world;
    const qint64 rule = world.storage.run([](storage::StorageContext& context) {
        storage::StoredRule stored;
        stored.name = QStringLiteral("Mute ads");
        stored.definition.matchJson = QStringLiteral(
            "{\"version\":1,\"field\":\"title\",\"op\":\"contains\",\"value\":\"ad\"}");
        stored.definition.actionJson =
            QStringLiteral("{\"version\":1,\"actions\":[{\"type\":\"mark_read\"}]}");
        qint64 id = 0;
        test::StorageFixture::check(
            storage::RuleRepository(context.db).insert(stored, &id));
        return id;
    });
    ui::IngestActivity activity;
    ui::AppContext context = world.context();
    context.activity = &activity;
    ui::RulesEditor editor(context);
    auto* list = editor.findChild<QListWidget*>(QStringLiteral("rules.list"));
    REQUIRE(list != nullptr);
    REQUIRE(waitUntil([&] { return list->count() == 1; }));
    CHECK(list->item(0)->text().contains(QStringLiteral("Matched since Tide started: 0")));
    activity.recordMatches(1, {{rule, 4}});
    CHECK(list->item(0)->text().contains(QStringLiteral("Matched since Tide started: 4")));
    CHECK(list->item(0)->checkState() == Qt::Checked);
    settle(world.storage);
}

// ---- Reduced motion

TEST_CASE("the loading spinner stands still with Reduce Motion", "[audit_ui]") {
    ui::ThemeManager::setReducedMotionOverrideForTests(false);
    ui::StateView moving(nullptr);
    moving.setState(ui::StateView::State::Loading, QStringLiteral("Loading"));
    moving.show();
    CHECK(moving.isSpinning());

    ui::ThemeManager::setReducedMotionOverrideForTests(true);
    ui::StateView still(nullptr);
    still.setState(ui::StateView::State::Loading, QStringLiteral("Loading"));
    still.show();
    CHECK_FALSE(still.isSpinning());
    ui::ThemeManager::setReducedMotionOverrideForTests(std::nullopt);
}

// ---- Source forms

TEST_CASE("source fields are drawn after their types, advanced ones folded away", "[audit_ui]") {
    services::SourceForm form;
    const auto add = [&](const char* key, services::SourceFieldType type, bool advanced) {
        services::SourceField field;
        field.key = QLatin1String(key);
        field.type = type;
        field.label = QLatin1String(key);
        field.advanced = advanced;
        if (type == services::SourceFieldType::Choice) {
            field.choices = {{QStringLiteral("a"), QStringLiteral("A")},
                             {QStringLiteral("b"), QStringLiteral("B")}};
            field.defaultValue = QStringLiteral("b");
        }
        if (type == services::SourceFieldType::Number) {
            field.minimum = 1;
            field.maximum = 9;
            field.defaultValue = QStringLiteral("4");
        }
        if (type == services::SourceFieldType::Toggle) field.defaultValue = QStringLiteral("true");
        form.fields.append(field);
    };
    add("choice", services::SourceFieldType::Choice, false);
    add("number", services::SourceFieldType::Number, false);
    add("toggle", services::SourceFieldType::Toggle, false);
    add("secret", services::SourceFieldType::Password, true);

    ui::SourceFormWidget fields;
    fields.setForm(nullptr, form);
    fields.show();
    CHECK(fields.findChild<QComboBox*>(QStringLiteral("source.field.choice")) != nullptr);
    CHECK(fields.findChild<QSpinBox*>(QStringLiteral("source.field.number")) != nullptr);
    const services::SourceValues values = fields.values();
    CHECK(values.value(QStringLiteral("choice")) == QStringLiteral("b"));
    CHECK(values.value(QStringLiteral("number")) == QStringLiteral("4"));
    CHECK(values.value(QStringLiteral("toggle")) == QStringLiteral("true"));

    auto* secret = fields.findChild<QLineEdit*>(QStringLiteral("source.field.secret"));
    REQUIRE(secret != nullptr);
    CHECK(secret->echoMode() == QLineEdit::Password);
    CHECK_FALSE(secret->isVisible());
    auto* disclose = fields.findChild<QToolButton*>(QStringLiteral("source.advanced"));
    REQUIRE(disclose != nullptr);
    disclose->click();
    CHECK(secret->isVisible());
}

TEST_CASE("an HTML source previews its rows in the add dialog and on Discover", "[audit_ui]") {
    World world;
    test::LocalHttpFixture server;
    test::ScriptedRoute route;
    route.respond(200, kPage, "text/html");
    server.route("/news", route);
    net::HttpFetcher fetcher(test::fixtureOptions());
    MemoryKeychain keychain;
    services::SourceRegistry sources(fetcher, &keychain);
    ui::AppContext context = world.context();
    context.sources = &sources;

    const auto check = [&](QWidget& dialog) {
        const auto field = [&](const char* name) {
            return dialog.findChild<QLineEdit*>(QLatin1String(name));
        };
        REQUIRE(field("source.field.url") != nullptr);
        field("source.field.url")->setText(server.url("/news").toString());
        field("source.field.item")->setText(QStringLiteral(".post"));
        auto* preview = dialog.findChild<QPushButton*>(QStringLiteral("source.preview"));
        REQUIRE(preview != nullptr);
        preview->click();
        auto* rows = dialog.findChild<QListWidget*>(QStringLiteral("source.preview_list"));
        REQUIRE(waitUntil([&] { return rows->count() == 2; }, 10000));
        CHECK(rows->item(0)->text().startsWith(QStringLiteral("First row")));
        CHECK(countRows(world.storage, "SELECT count(*) FROM feed") == 0);
    };

    ui::AddFeedDialog add(context);
    add.setActiveTab(1);
    auto* adapters = add.findChild<QComboBox*>(QStringLiteral("add_feed.adapter"));
    adapters->setCurrentIndex(adapters->findData(QStringLiteral("html_scrape")));
    add.show();
    check(add);

    ui::DiscoverPage discover(context);
    QDialog* dialog = discover.createAdapterDialog(QStringLiteral("html_scrape"));
    REQUIRE(dialog != nullptr);
    dialog->show();
    check(*dialog);
    delete dialog;
    settle(world.storage);
}

// ---- Keyboard order

TEST_CASE("Tab follows the layout, not the order of creation", "[audit_ui]") {
    QWidget root;
    auto* layout = new QVBoxLayout(&root);
    auto* last = new QPushButton(QStringLiteral("last"), &root);
    auto* first = new QPushButton(QStringLiteral("first"), &root);
    auto* middle = new QLineEdit(&root);
    layout->addWidget(first);
    layout->addWidget(middle);
    layout->addWidget(last);
    ui::orderFocusByLayout(&root);
    root.show();
    root.activateWindow();
    first->setFocus();
    REQUIRE(waitUntil([&] { return QApplication::focusWidget() == first; }));
    for (QWidget* expected : std::initializer_list<QWidget*>{middle, last, first}) {
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
        CHECK(QApplication::focusWidget() == expected);
    }
}

TEST_CASE("the add dialog is tabbed top to bottom", "[audit_ui]") {
    World world;
    ui::AddFeedDialog dialog(world.context());
    dialog.show();
    dialog.activateWindow();
    auto* url = dialog.findChild<QLineEdit*>(QStringLiteral("add_feed.url"));
    url->setText(QStringLiteral("https://site.example/feed"));
    url->setFocus();
    const auto next = [&] {
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
        return QApplication::focusWidget()->objectName();
    };
    REQUIRE(waitUntil([&] { return QApplication::focusWidget() == url; }));
    CHECK(next() == QStringLiteral("add_feed.find"));
    CHECK(next() == QStringLiteral("add_feed.candidates"));
    CHECK(next() == QStringLiteral("add_feed.folder"));
    CHECK(next() == QStringLiteral("add_feed.poll_override"));
    settle(world.storage);
}

TEST_CASE("the main window is tabbed from the rail to the list to the reader", "[audit_ui]") {
    World world;
    world.feedWithPosts(QStringLiteral("News"), 3);
    ui::MainWindow window(world.context());
    window.show();
    settle(world.storage);
    QWidget* rail = window.iconRail();
    QWidget* list = window.activeArticlePane()->findChild<ui::ArticleListView*>();
    QWidget* reader = window.readerPane();

    QWidget* start = rail;
    for (int i = 0; i < 1000 && !(rail->isAncestorOf(start) && start->focusPolicy() != Qt::NoFocus);
         ++i) {
        start = start->nextInFocusChain();
    }
    REQUIRE(rail->isAncestorOf(start));
    int listAt = -1;
    int readerAt = -1;
    QWidget* widget = start;
    for (int i = 0; i < 1000; ++i, widget = widget->nextInFocusChain()) {
        if (i > 0 && widget == start) break;
        if ((widget->focusPolicy() & Qt::TabFocus) == 0) continue;
        if (widget == list && listAt < 0) listAt = i;
        if (reader->isAncestorOf(widget) && readerAt < 0) readerAt = i;
    }
    CHECK(listAt > 0);
    CHECK(readerAt > listAt);
}

// ---- Contrast

TEST_CASE("list text meets 4.5:1 on every list background", "[audit_ui]") {
    for (const ui::Theme& base : {ui::Theme::light(), ui::Theme::dark(), ui::Theme::sepia()}) {
        for (const ui::Theme& theme : {base, ui::Theme::highContrast(base)}) {
            const std::pair<const char*, QColor> texts[] = {{"text", theme.text},
                                                            {"muted", theme.muted},
                                                            {"dimmed", theme.dimmed},
                                                            {"fresh", theme.fresh}};
            const std::pair<const char*, QColor> backgrounds[] = {{"rail", theme.rail},
                                                                  {"surface", theme.surface},
                                                                  {"raised", theme.raised},
                                                                  {"selection", theme.selection}};
            for (const auto& [textName, text] : texts) {
                for (const auto& [backName, back] : backgrounds) {
                    INFO(theme.name.toStdString() << (theme.isHighContrast ? " high contrast " : " ")
                                                  << textName << " on " << backName);
                    CHECK(ui::Theme::contrastRatio(text, back) >= 4.5);
                }
            }
        }
    }
}
