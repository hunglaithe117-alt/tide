// FeedsListPage: the two tabs, what each row shows, opening a row, the context menu actions, and
// the drill-down page it leads to.
#include "core/ready_future.h"
#include <catch2/catch_test_macros.hpp>

#include <QAccessible>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTest>

#include "net/http_fetcher.h"
#include "services/article_actions.h"
#include "services/fetch_scheduler.h"
#include "services/library.h"
#include "storage/repositories/saved_search_repository.h"
#include "storage/storage_engine.h"
#include "ui/app_context.h"
#include "ui/article_pane.h"
#include "ui/dialogs/feed_diagnostics_dialog.h"
#include "ui/dialogs/feed_settings_dialog.h"
#include "ui/list/article_list_model.h"
#include "ui/list/article_list_view.h"
#include "ui/shell/feeds_list_page.h"
#include "ui/shell/main_window.h"
#include "ui/ui_test_support.h"
#include "ui/widgets/state_view.h"
#include "ui/widgets/tab_strip.h"

using namespace tide;
using test::clickButton;
using test::countRows;
using test::onNextDialog;
using test::settle;
using test::waitUntil;

namespace {

// The roles FeedsListPage stores on its items.
constexpr int kUnreadRole = Qt::UserRole + 4;
constexpr int kFailingRole = Qt::UserRole + 5;

qint64 addSavedSearch(test::StorageFixture& storage, const QString& name, const QString& query) {
    return storage.run([&](storage::StorageContext& context) {
        storage::SavedSearch search;
        search.name = name;
        search.query = query;
        search.createdAt = 1;
        qint64 id = 0;
        test::StorageFixture::check(
            storage::SavedSearchRepository(context.db).insert(search, &id));
        return id;
    });
}

struct Fixture {
    test::StorageFixture storage;
    services::ArticleActions actions{storage.engine(), storage.settings()};
    services::Library library{storage.engine(), nullptr};
    qint64 folder = test::addFolder(storage, QStringLiteral("Tech"));
    qint64 healthy = test::addFeed(storage, QStringLiteral("Healthy"), folder);
    qint64 failing = addFailing();
    qint64 tag = test::addTag(storage, QStringLiteral("keep"));
    qint64 starredArticle =
        test::addArticle(storage, healthy, {QStringLiteral("rust news"), 2000});
    qint64 plainArticle = test::addArticle(storage, healthy, {QStringLiteral("other news"), 1000});

    Fixture() = default;

    qint64 addFailing() {
        Feed feed;
        feed.title = QStringLiteral("Broken");
        feed.url = QStringLiteral("https://feeds.example/broken");
        const qint64 id = storage.addFeed(feed);
        storage.run([id](storage::StorageContext& context) {
            storage::Statement statement(
                context.db,
                "UPDATE feed SET error_count = 3, last_error = 'HTTP 500' WHERE id = ?1", "fail");
            test::StorageFixture::check(statement.bind(1, id));
            bool row = false;
            test::StorageFixture::check(statement.step(&row));
            return true;
        });
        return id;
    }

    ui::AppContext context() {
        ui::AppContext context;
        context.engine = &storage.engine();
        context.settings = &storage.settings();
        context.articleActions = &actions;
        context.library = &library;
        return context;
    }

    QString title(qint64 feed) { return storage.feed(feed).displayTitle(); }
};

struct Page {
    ui::FeedsListPage page;

    explicit Page(const ui::AppContext& context) : page(context) {
        page.resize(300, 500);
        page.show();
    }

    QListWidget* list() const { return page.findChild<QListWidget*>(); }
    void tab(int index) { page.findChild<ui::TabStrip*>()->setCurrentIndex(index); }

    QStringList names() const {
        QStringList out;
        for (int i = 0; i < list()->count(); ++i) out << list()->item(i)->text();
        return out;
    }
    QListWidgetItem* item(const QString& name) const {
        const auto found = list()->findItems(name, Qt::MatchExactly);
        return found.isEmpty() ? nullptr : found.first();
    }
    bool waitFor(const QString& name) {
        return waitUntil([&] { return item(name) != nullptr; });
    }
    void click(const QString& name) {
        QTest::mouseClick(list()->viewport(), Qt::LeftButton, Qt::NoModifier,
                          list()->visualItemRect(item(name)).center());
    }

    // Opens the context menu of a row (none: of the empty space) and returns the action texts.
    // When `choose` names one of them it is triggered.
    QStringList menu(const QString& row, const QString& choose = {}) {
        const QPoint at = row.isEmpty()
                              ? QPoint(10, list()->viewport()->height() - 5)
                              : list()->visualItemRect(item(row)).center();
        QStringList texts;
        QTimer::singleShot(0, qApp, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (menu == nullptr) return;
            QAction* chosen = nullptr;
            for (QAction* action : menu->actions()) {
                if (action->isSeparator()) continue;
                texts << action->text();
                if (!choose.isEmpty() && action->text() == choose) chosen = action;
            }
            menu->close();
            if (chosen != nullptr) chosen->trigger();
        });
        emit list()->customContextMenuRequested(at);
        return texts;
    }
};

}  // namespace

// ---- Rows

TEST_CASE("My feeds rows show name, icon, unread count and the failing mark", "[feeds_list]") {
    Fixture f;
    Page page(f.context());
    QSignalSpy total(&page.page, &ui::FeedsListPage::totalUnreadChanged);
    REQUIRE(page.waitFor(QStringLiteral("Healthy")));
    REQUIRE(page.list()->count() == 2);

    const QListWidgetItem* healthy = page.item(QStringLiteral("Healthy"));
    const QListWidgetItem* broken = page.item(QStringLiteral("Broken"));
    CHECK_FALSE(healthy->icon().isNull());
    CHECK(healthy->data(kUnreadRole).toInt() == 2);
    CHECK_FALSE(healthy->data(kFailingRole).toBool());
    CHECK(healthy->data(Qt::AccessibleTextRole).toString() == "Healthy, 2 unread");
    CHECK(broken->data(kUnreadRole).toInt() == 0);
    CHECK(broken->data(kFailingRole).toBool());
    CHECK(broken->toolTip() == "HTTP 500");
    CHECK(broken->data(Qt::AccessibleTextRole).toString() == "Broken");
    CHECK(broken->data(Qt::AccessibleDescriptionRole).toString() == "Not updating: HTTP 500");

    // What a screen reader is given.
    QAccessibleInterface* list = QAccessible::queryAccessibleInterface(page.list());
    CHECK(list->child(page.list()->row(healthy))->text(QAccessible::Name) == "Healthy, 2 unread");

    // Reading an article updates the row and the total.
    f.actions.markRead({f.plainArticle});
    CHECK(waitUntil([&] {
        const QListWidgetItem* row = page.item(QStringLiteral("Healthy"));
        return row != nullptr && row->data(kUnreadRole).toInt() == 1;
    }));
    REQUIRE_FALSE(total.isEmpty());
    CHECK(total.last().at(0).toInt() == 1);
}

TEST_CASE("My folders lists folders, tags and saved searches under headings", "[feeds_list]") {
    Fixture f;
    addSavedSearch(f.storage, QStringLiteral("Rust"), QStringLiteral("rust"));
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("Healthy")));
    page.tab(1);
    CHECK(page.names()
          == QStringList{"Folders", "Tech", "Tags", "#keep", "Saved searches", "Rust"});
    CHECK(page.item(QStringLiteral("Folders"))->flags() == Qt::NoItemFlags);
    CHECK_FALSE(page.item(QStringLiteral("#keep"))->icon().isNull());
    page.tab(0);
    CHECK(page.list()->count() == 2);
}

TEST_CASE("a reload keeps the scroll position and the chosen row", "[feeds_list]") {
    Fixture f;
    for (int i = 0; i < 60; ++i) test::addFeed(f.storage, QStringLiteral("Feed %1").arg(i, 2));
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("Healthy")));
    page.list()->setCurrentItem(page.item(QStringLiteral("Feed 40")));
    page.list()->scrollToItem(page.list()->currentItem(), QAbstractItemView::PositionAtCenter);
    const int scrolled = page.list()->verticalScrollBar()->value();
    REQUIRE(scrolled > 0);

    // A background fetch or a read article rebuilds the rows.
    f.actions.markRead({f.plainArticle});
    REQUIRE(waitUntil([&] {
        return page.item(QStringLiteral("Healthy"))->data(kUnreadRole).toInt() == 1;
    }));
    CHECK(page.list()->verticalScrollBar()->value() == scrolled);
    REQUIRE(page.list()->currentItem() != nullptr);
    CHECK(page.list()->currentItem()->text() == "Feed 40");

    // The other tab starts at its own top.
    page.tab(1);
    CHECK(page.list()->verticalScrollBar()->value() == 0);
}

// ---- Opening a row

TEST_CASE("choosing a row asks for its page", "[feeds_list]") {
    Fixture f;
    addSavedSearch(f.storage, QStringLiteral("Rust"), QStringLiteral("rust"));
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("Healthy")));
    QSignalSpy chosen(&page.page, &ui::FeedsListPage::pageSelected);
    const auto pick = [&](const QString& name) {
        chosen.clear();
        page.click(name);
        REQUIRE_FALSE(chosen.isEmpty());
        return chosen.first().at(0).value<ui::ArticlePage>();
    };

    ui::ArticlePage got = pick(QStringLiteral("Healthy"));
    CHECK(got.scope.kind == Scope::Kind::Feed);
    CHECK(got.scope.id == f.healthy);
    CHECK(got.title == "Healthy");
    CHECK(got.canGoBack);
    CHECK(got.canEdit);

    page.tab(1);
    got = pick(QStringLiteral("Tech"));
    CHECK(got.scope.kind == Scope::Kind::Folder);
    CHECK(got.scope.id == f.folder);
    CHECK(got.scope.recursive);
    CHECK(got.canEdit);
    got = pick(QStringLiteral("#keep"));
    CHECK(got.scope.kind == Scope::Kind::Tag);
    CHECK(got.scope.id == f.tag);
    CHECK_FALSE(got.canEdit);
    got = pick(QStringLiteral("Rust"));
    CHECK(got.scope.kind == Scope::Kind::Search);
    CHECK_FALSE(got.canEdit);

    chosen.clear();
    page.click(QStringLiteral("Folders"));  // A heading leads nowhere.
    CHECK(chosen.isEmpty());

    page.list()->setCurrentItem(page.item(QStringLiteral("Tech")));
    QTest::keyClick(page.list(), Qt::Key_Return);
    CHECK_FALSE(chosen.isEmpty());
}

TEST_CASE("a saved search opens with the same meaning as typing it", "[feeds_list]") {
    Fixture f;
    f.actions.markRead({f.plainArticle});
    settle(f.storage);

    struct Case {
        const char* query;
        QStringList expected;
    };
    const std::vector<Case> cases{{"news", {"rust news", "other news"}},
                                  {"is:unread", {"rust news"}},
                                  {"is:unread news", {"rust news"}},
                                  {"rust-news", {"rust news"}},
                                  {"news -rust", {"other news"}},
                                  {"-rust", {"other news"}},
                                  {"don't", {}}};
    for (const Case& c : cases) addSavedSearch(f.storage, c.query, c.query);

    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("Healthy")));
    page.tab(1);
    ui::ArticlePane pane(f.context());
    pane.resize(320, 600);
    pane.show();
    QObject::connect(&page.page, &ui::FeedsListPage::pageSelected, &pane,
                     &ui::ArticlePane::showPage);
    auto* view = pane.findChild<ui::ArticleListView*>();
    auto* model = static_cast<ui::ArticleListModel*>(view->model());

    for (const Case& c : cases) {
        INFO("saved search " << c.query);
        page.click(QString::fromLatin1(c.query));
        REQUIRE(waitUntil([&] { return model->state() != ui::ArticleListModel::State::Loading; }));
        CHECK(model->state() == ui::ArticleListModel::State::Ready);
        CHECK(model->error() == QString());
        QStringList titles;
        for (int row = 0; row < model->rowCount(); ++row) {
            if (const ui::ArticleRow* article = model->articleAt(row)) {
                titles << article->item.title;
            }
        }
        titles.sort();
        QStringList expected = c.expected;
        expected.sort();
        CHECK(titles == expected);
    }
}

TEST_CASE("a saved search for a feed that is gone does not show everything", "[feeds_list]") {
    Fixture f;
    ui::ArticlePane pane(f.context());
    pane.show();
    auto* view = pane.findChild<ui::ArticleListView*>();
    auto* model = static_cast<ui::ArticleListModel*>(view->model());
    ui::ArticlePage page;
    page.scope = Scope::search(QStringLiteral("feed:Gone is:unread"));
    pane.showPage(page);
    REQUIRE(waitUntil([&] { return model->state() != ui::ArticleListModel::State::Loading; }));
    CHECK(model->state() == ui::ArticleListModel::State::Failed);
    CHECK(model->rowCount() == 0);
    pane.markAllRead();
    settle(f.storage);
    CHECK(countRows(f.storage, "SELECT count(*) FROM article WHERE is_read = 1") == 0);
}

TEST_CASE("mark all read on a saved search marks only what it finds", "[feeds_list]") {
    Fixture f;
    ui::ArticlePane pane(f.context());
    pane.show();
    auto* view = pane.findChild<ui::ArticleListView*>();
    auto* model = static_cast<ui::ArticleListModel*>(view->model());
    ui::ArticlePage page;
    page.scope = Scope::search(QStringLiteral("news -other"));
    pane.showPage(page);
    REQUIRE(waitUntil([&] { return model->state() == ui::ArticleListModel::State::Ready; }));
    pane.markAllRead();
    CHECK(waitUntil([&] {
        return countRows(f.storage, "SELECT count(*) FROM article WHERE is_read = 1") == 1;
    }));
    settle(f.storage);
    CHECK(countRows(f.storage, "SELECT count(*) FROM article WHERE is_read = 1") == 1);
}

// ---- Context menu

TEST_CASE("each kind of row offers its actions", "[feeds_list]") {
    Fixture f;
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("Healthy")));
    CHECK(page.menu(QStringLiteral("Healthy"))
          == QStringList{"New Folder...", "Feed Settings...", "Diagnostics...", "Rename...",
                         "Copy Feed URL", "Move to Folder...", "Unsubscribe..."});
    CHECK(page.menu({}) == QStringList{"New Folder..."});
    page.tab(1);
    CHECK(page.menu(QStringLiteral("Tech"))
          == QStringList{"New Folder...", "New Subfolder...", "Move to Folder...", "Move Up",
                         "Move Down", "Delete folder..."});
    CHECK(page.menu(QStringLiteral("#keep"))
          == QStringList{"New Folder...", "Edit Tag...", "Delete Tag..."});

    // Without a library there is nothing to offer.
    ui::AppContext bare = f.context();
    bare.library = nullptr;
    Page empty(bare);
    CHECK(empty.menu({}).isEmpty());
}

TEST_CASE("Refresh feed asks the scheduler for that feed only", "[feeds_list]") {
    Fixture f;
    // Nothing leaves this process: the scheduler's transport is replaced.
    struct NoIngest final : services::IFeedIngestor {
        QFuture<services::IngestOutcome> ingest(services::IngestJob) override {
            return core::makeReadyFuture(services::IngestOutcome{});
        }
    } ingestor;
    net::HttpFetcher fetcher;
    QVector<qint64> fetched;
    services::SchedulerOptions options;
    options.transport = [&](const Feed& feed, const net::FetchRequest&) {
        fetched.append(feed.id);
        return core::makeReadyFuture(net::FetchResult{});
    };
    services::FetchScheduler scheduler(f.storage.engine(), fetcher, f.storage.settings(), ingestor,
                                       nullptr, options);
    ui::AppContext context = f.context();
    context.scheduler = &scheduler;
    Page page(context);
    REQUIRE(page.waitFor(QStringLiteral("Healthy")));

    CHECK(page.menu(QStringLiteral("Healthy"), QStringLiteral("Refresh feed"))
              .contains(QStringLiteral("Refresh feed")));
    CHECK(waitUntil([&] { return fetched == QVector<qint64>{f.healthy}; }));
    settle(f.storage);
}

TEST_CASE("Feed Settings and Diagnostics open for the chosen feed", "[feeds_list]") {
    Fixture f;
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("Broken")));
    page.menu(QStringLiteral("Broken"), QStringLiteral("Feed Settings..."));
    auto* settings = page.page.findChild<ui::FeedSettingsDialog*>();
    REQUIRE(settings != nullptr);
    CHECK(settings->isVisible());
    auto* custom = settings->findChild<QLineEdit*>(QStringLiteral("feed_settings.custom_title"));
    REQUIRE(custom != nullptr);
    auto* save = settings->findChild<QPushButton*>(QStringLiteral("feed_settings.save"));
    REQUIRE(waitUntil([&] { return save->isEnabled(); }));
    custom->setText(QStringLiteral("Mended"));
    save->click();
    CHECK(waitUntil([&] { return f.title(f.failing) == "Mended"; }));
    CHECK(f.title(f.healthy) == "Healthy");
    REQUIRE(page.waitFor(QStringLiteral("Mended")));

    page.menu(QStringLiteral("Mended"), QStringLiteral("Diagnostics..."));
    auto* diagnostics = page.page.findChild<ui::FeedDiagnosticsDialog*>();
    REQUIRE(diagnostics != nullptr);
    CHECK(diagnostics->isVisible());
    diagnostics->close();
}

TEST_CASE("Rename asks for a name and Cancel changes nothing", "[feeds_list]") {
    Fixture f;
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("Healthy")));

    QString offered;
    auto seen = onNextDialog([&](QWidget* dialog) {
        auto* input = qobject_cast<QInputDialog*>(dialog);
        offered = input->textValue();
        input->setTextValue(QStringLiteral("Discarded"));
        input->reject();
    });
    page.menu(QStringLiteral("Healthy"), QStringLiteral("Rename..."));
    REQUIRE(*seen);
    CHECK(offered == "Healthy");
    settle(f.storage);
    CHECK(f.title(f.healthy) == "Healthy");

    seen = onNextDialog([](QWidget* dialog) {
        auto* input = qobject_cast<QInputDialog*>(dialog);
        input->setTextValue(QStringLiteral("  Renamed  "));
        input->accept();
    });
    page.menu(QStringLiteral("Healthy"), QStringLiteral("Rename..."));
    REQUIRE(*seen);
    CHECK(page.waitFor(QStringLiteral("Renamed")));

    // An empty name brings the publisher's title back.
    seen = onNextDialog([](QWidget* dialog) {
        auto* input = qobject_cast<QInputDialog*>(dialog);
        input->setTextValue(QString());
        input->accept();
    });
    page.menu(QStringLiteral("Renamed"), QStringLiteral("Rename..."));
    REQUIRE(*seen);
    CHECK(page.waitFor(QStringLiteral("Healthy")));
}

TEST_CASE("Unsubscribe deletes only after the user confirms", "[feeds_list]") {
    Fixture f;
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("Healthy")));
    const auto feeds = [&] { return countRows(f.storage, "SELECT count(*) FROM feed"); };

    QString asked;
    auto seen = onNextDialog([&](QWidget* dialog) {
        asked = qobject_cast<QMessageBox*>(dialog)->text();
        clickButton(dialog, QStringLiteral("Cancel"));
    });
    page.menu(QStringLiteral("Healthy"), QStringLiteral("Unsubscribe..."));
    REQUIRE(waitUntil([&] { return *seen; }));
    CHECK(asked.contains(QStringLiteral("Healthy")));
    settle(f.storage);
    CHECK(feeds() == 2);
    CHECK(countRows(f.storage, "SELECT count(*) FROM article") == 2);

    seen = onNextDialog(
        [](QWidget* dialog) { clickButton(dialog, QStringLiteral("Unsubscribe")); });
    page.menu(QStringLiteral("Healthy"), QStringLiteral("Unsubscribe..."));
    REQUIRE(waitUntil([&] { return *seen; }));
    CHECK(waitUntil([&] { return feeds() == 1; }));
    CHECK(waitUntil([&] { return page.item(QStringLiteral("Healthy")) == nullptr; }));
}

TEST_CASE("Delete folder confirms first and keeps the feeds", "[feeds_list]") {
    Fixture f;
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("Healthy")));
    page.tab(1);
    const auto folders = [&] { return countRows(f.storage, "SELECT count(*) FROM folder"); };

    auto seen = onNextDialog(
        [](QWidget* dialog) { clickButton(dialog, QStringLiteral("Cancel")); });
    page.menu(QStringLiteral("Tech"), QStringLiteral("Delete folder..."));
    REQUIRE(waitUntil([&] { return *seen; }));
    settle(f.storage);
    CHECK(folders() == 1);

    QString asked;
    seen = onNextDialog([&](QWidget* dialog) {
        asked = qobject_cast<QMessageBox*>(dialog)->text();
        clickButton(dialog, QStringLiteral("Delete"));
    });
    page.menu(QStringLiteral("Tech"), QStringLiteral("Delete folder..."));
    REQUIRE(waitUntil([&] { return *seen; }));
    CHECK(asked.contains(QStringLiteral("1 feed")));
    CHECK(waitUntil([&] { return folders() == 0; }));
    CHECK(countRows(f.storage, "SELECT count(*) FROM feed") == 2);
    CHECK_FALSE(f.storage.feed(f.healthy).folderId.has_value());
}

TEST_CASE("New Folder creates the typed folder", "[feeds_list]") {
    Fixture f;
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("Healthy")));
    auto seen = onNextDialog([](QWidget* dialog) {
        auto* input = qobject_cast<QInputDialog*>(dialog);
        input->setTextValue(QStringLiteral(" Science "));
        input->accept();
    });
    page.menu({}, QStringLiteral("New Folder..."));
    REQUIRE(*seen);
    page.tab(1);
    CHECK(page.waitFor(QStringLiteral("Science")));
}

// ---- The drill-down page

TEST_CASE("Edit on a feed's or folder's page edits it", "[feeds_list]") {
    Fixture f;
    ui::MainWindow window(f.context());
    window.show();
    window.switchTab(ui::RailTab::Feeds);
    auto* feeds = window.findChild<ui::FeedsListPage*>();
    REQUIRE(feeds != nullptr);
    auto* list = feeds->findChild<QListWidget*>();
    REQUIRE(waitUntil([&] { return list->count() == 2; }));

    const auto openRow = [&](const QString& name) {
        const auto rows = list->findItems(name, Qt::MatchExactly);
        REQUIRE(rows.size() == 1);
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier,
                          list->visualItemRect(rows.first()).center());
    };
    const auto editButton = [&]() -> QPushButton* {
        for (QPushButton* button : window.activeArticlePane()->findChildren<QPushButton*>()) {
            if (button->text() == QStringLiteral("Edit")) return button;
        }
        return nullptr;
    };

    openRow(QStringLiteral("Healthy"));
    REQUIRE(editButton() != nullptr);
    CHECK(editButton()->isVisible());
    editButton()->click();
    auto* settings = window.findChild<ui::FeedSettingsDialog*>();
    REQUIRE(settings != nullptr);
    CHECK(settings->isVisible());
    settings->close();

    window.switchTab(ui::RailTab::Feeds);  // Back to the list.
    feeds->findChild<ui::TabStrip*>()->setCurrentIndex(1);
    REQUIRE(waitUntil([&] { return !list->findItems("Tech", Qt::MatchExactly).isEmpty(); }));
    openRow(QStringLiteral("Tech"));
    REQUIRE(editButton() != nullptr);
    auto seen = onNextDialog([](QWidget* dialog) {
        auto* input = qobject_cast<QInputDialog*>(dialog);
        input->setTextValue(QStringLiteral("Technology"));
        input->accept();
    });
    editButton()->click();
    REQUIRE(waitUntil([&] { return *seen; }));
    CHECK(waitUntil([&] {
        return countRows(f.storage, "SELECT count(*) FROM folder WHERE name = 'Technology'") == 1;
    }));
    CHECK(waitUntil([&] {
        for (const QLabel* label : window.activeArticlePane()->findChildren<QLabel*>()) {
            if (label->text() == QStringLiteral("Technology")) return true;
        }
        return false;
    }));
}
