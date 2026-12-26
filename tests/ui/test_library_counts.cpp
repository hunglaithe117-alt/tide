// T4.2 against the app's feed list (ui/shell/feeds_list_page.cpp): load time, unread counts in the
// rows, the Unread tab and the Dock badge, the error marks, and Today across midnight.
#include <catch2/catch_test_macros.hpp>

#include <QAbstractItemModel>
#include <QDateTime>
#include <QElapsedTimer>
#include <QImage>
#include <QListWidget>
#include <QSignalSpy>
#include <QTest>
#include <QTimeZone>

#include <algorithm>

#include "platform/interfaces/dock_badge_bridge.h"
#include "services/article_actions.h"
#include "services/ingest_pipeline.h"
#include "services/library.h"
#include "ui/app_context.h"
#include "ui/article_pane.h"
#include "ui/list/article_list_model.h"
#include "ui/shell/feeds_list_page.h"
#include "ui/shell/main_window.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"
#include "ui/ui_test_support.h"
#include "ui/widgets/tab_strip.h"

using namespace tide;
using test::addArticle;
using test::addFeed;
using test::settle;
using test::waitUntil;

namespace {

// The roles FeedsListPage stores on its items.
constexpr int kUnreadRole = Qt::UserRole + 4;

qint64 noonToday() {
    return QDateTime(QDate::currentDate(), QTime(12, 0)).toSecsSinceEpoch();
}

struct Badge final : platform::IDockBadgeBridge {
    void setUnreadCount(int count) override {
        if (counts.isEmpty() || counts.last() != count) counts.append(count);
    }
    QVector<int> counts;  // Each change.
};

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

    QVector<qint64> posts(qint64 feed, const QString& prefix, int count) {
        QVector<qint64> ids;
        for (int i = 0; i < count; ++i) {
            ids.append(addArticle(storage, feed,
                                  {QStringLiteral("%1 %2").arg(prefix).arg(i), noonToday() - i}));
        }
        return ids;
    }

    // The unread count by a direct repository query.
    int unread(const Scope& scope) {
        return storage.run([&](storage::StorageContext& context) {
            storage::PageFilter filter;
            filter.unreadOnly = true;
            int count = -1;
            test::StorageFixture::check(
                storage::ArticleRepository(context.db).count(scope, filter, &count));
            return count;
        });
    }
};

QListWidgetItem* row(const QWidget& page, const QString& name) {
    const auto* list = page.findChild<QListWidget*>(QStringLiteral("feedsListPage.list"));
    const auto found = list->findItems(name, Qt::MatchExactly);
    return found.isEmpty() ? nullptr : found.first();
}

int rowUnread(const QWidget& page, const QString& name) {
    const QListWidgetItem* item = row(page, name);
    return item != nullptr ? item->data(kUnreadRole).toInt() : -1;
}

int countColour(const QImage& image, const QColor& color) {
    int found = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QColor pixel = image.pixelColor(x, y);
            if (std::abs(pixel.red() - color.red()) + std::abs(pixel.green() - color.green())
                    + std::abs(pixel.blue() - color.blue())
                < 90) {  // Thin strokes are blended into the background at their edges.
                ++found;
            }
        }
    }
    return found;
}

}  // namespace

// ---- (a)

TEST_CASE("100 feeds load in under 20 ms with the counts the database holds", "[feeds_list]") {
    World world;
    QVector<qint64> feeds;
    for (int i = 0; i < 100; ++i) {
        feeds.append(addFeed(world.storage, QStringLiteral("Feed %1").arg(i, 3, 10, QChar('0'))));
        world.posts(feeds.last(), QStringLiteral("feed %1").arg(i), i % 7);
    }
    ui::AppContext context = world.context();

    QElapsedTimer timer;
    timer.start();
    ui::FeedsListPage page(context);
    const auto* list = page.findChild<QListWidget*>(QStringLiteral("feedsListPage.list"));
    while (list->count() != 100 && timer.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
    }
    const double ms = timer.nsecsElapsed() / 1e6;

    REQUIRE(list->count() == 100);
    INFO("loaded in " << ms << " ms");
    CHECK(ms < 20.0 * test::kTimeScale);
    for (int i = 0; i < 100; ++i) {
        CHECK(rowUnread(page, QStringLiteral("Feed %1").arg(i, 3, 10, QChar('0')))
              == world.unread(Scope::feed(feeds.at(i))));
    }
}

// ---- (b), (c), (d)

TEST_CASE("arrivals, reading and unsubscribing move every unread count exactly once",
          "[feeds_list]") {
    World world;
    const qint64 first = addFeed(world.storage, QStringLiteral("First"));
    const qint64 second = addFeed(world.storage, QStringLiteral("Second"));
    world.posts(first, QStringLiteral("first"), 4);
    world.posts(second, QStringLiteral("second"), 2);
    services::IngestPipeline pipeline(world.storage.engine(), nullptr);
    Badge badge;
    ui::AppContext context = world.context();
    context.dockBadge = &badge;
    ui::MainWindow window(context);
    window.show();
    auto* feeds = window.findChild<ui::FeedsListPage*>();
    auto* tabs = window.activeArticlePane()->findChild<ui::TabStrip*>();
    const auto counts = [&] {
        return QVector<int>{rowUnread(*feeds, QStringLiteral("First")),
                            rowUnread(*feeds, QStringLiteral("Second"))};
    };
    const auto unreadTab = [&](int count) {
        return tabs->tabText(1) == QStringLiteral("Unread (%1)").arg(count);
    };
    REQUIRE(waitUntil([&] { return counts() == QVector<int>{4, 2} && unreadTab(6); }));
    REQUIRE(badge.counts == QVector<int>{6});

    // The rows are patched: the list is never emptied or rebuilt for a change in articles.
    const auto* list = feeds->findChild<QListWidget*>(QStringLiteral("feedsListPage.list"));
    QSignalSpy removed(list->model(), &QAbstractItemModel::rowsRemoved);
    QSignalSpy reset(list->model(), &QAbstractItemModel::modelReset);

    // Five new posts in one feed, as a fetch delivers them.
    QByteArray items;
    for (int i = 0; i < 5; ++i) {
        const QByteArray guid = "new" + QByteArray::number(i);
        items += "<item><guid>" + guid + "</guid><title>" + guid + "</title></item>";
    }
    services::IngestJob job;
    job.feed = world.storage.feed(first);
    job.response.status = net::FetchStatus::Ok;
    job.response.httpStatus = 200;
    job.response.finalUrl = QUrl(job.feed.url);
    job.response.body = std::make_shared<const QByteArray>(
        "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>First</title>" + items
        + "</channel></rss>");
    job.startedAt = noonToday();
    job.finishedAt = noonToday();
    const auto ingested = pipeline.ingest(job);
    REQUIRE(waitUntil([&] { return ingested.isFinished(); }));
    REQUIRE(ingested.result().ok);

    CHECK(waitUntil([&] { return counts() == QVector<int>{9, 2} && unreadTab(11); }));
    settle(world.storage);
    QTest::qWait(250);
    CHECK(badge.counts == QVector<int>{6, 11});
    CHECK(world.unread(Scope::all()) == 11);

    // Three of them read.
    const QVector<qint64> three = world.storage.run([](storage::StorageContext& context) {
        storage::Statement statement(
            context.db, "SELECT id FROM article WHERE guid IN ('new0','new1','new2')", "ids");
        QVector<qint64> ids;
        bool more = false;
        for (;;) {
            test::StorageFixture::check(statement.step(&more));
            if (!more) return ids;
            ids.append(statement.integer64(0));
        }
    });
    REQUIRE(three.size() == 3);
    world.actions.markRead(three);
    CHECK(waitUntil([&] { return counts() == QVector<int>{6, 2} && unreadTab(8); }));
    settle(world.storage);
    QTest::qWait(250);
    CHECK(badge.counts == QVector<int>{6, 11, 8});
    CHECK(removed.isEmpty());
    CHECK(reset.isEmpty());

    // Unsubscribing takes the row and its unread posts with it.
    window.switchTab(ui::RailTab::Home);
    world.library.removeFeed(first);
    CHECK(waitUntil([&] { return row(*feeds, QStringLiteral("First")) == nullptr; }));
    CHECK(rowUnread(*feeds, QStringLiteral("Second")) == 2);
    CHECK(waitUntil([&] { return unreadTab(2); }));
    settle(world.storage);
    QTest::qWait(250);
    CHECK(badge.counts == QVector<int>{6, 11, 8, 2});
    const auto* model = window.activeArticlePane()->findChild<ui::ArticleListModel*>();
    CHECK(model->rowCount() == 3);  // One heading and the second feed's two posts.
    settle(world.storage);
}

// ---- (e)

TEST_CASE("two errors mark a row, and a switched-off feed is marked in red", "[feeds_list]") {
    World world;
    const auto failing = [&](const QString& name, int errors, bool disabled) {
        Feed feed;
        feed.title = name;
        feed.url = QStringLiteral("https://feeds.example/") + name;
        const qint64 id = world.storage.addFeed(feed);
        world.storage.run([&](storage::StorageContext& context) {
            storage::Statement statement(context.db,
                                         "UPDATE feed SET error_count = ?1, disabled = ?2, "
                                         "last_error = 'HTTP 500' WHERE id = ?3",
                                         "fail");
            test::StorageFixture::check(statement.bind(1, errors));
            test::StorageFixture::check(statement.bind(2, disabled ? 1 : 0));
            test::StorageFixture::check(statement.bind(3, id));
            bool more = false;
            test::StorageFixture::check(statement.step(&more));
            return true;
        });
    };
    failing(QStringLiteral("once"), 1, false);
    failing(QStringLiteral("twice"), 2, false);
    failing(QStringLiteral("off"), 0, true);

    ui::FeedsListPage page(world.context());
    page.resize(300, 300);
    page.show();
    auto* list = page.findChild<QListWidget*>(QStringLiteral("feedsListPage.list"));
    REQUIRE(waitUntil([&] { return list->count() == 3; }));
    settle(world.storage);

    const ui::Theme theme = ui::themeOf(nullptr);
    const auto painted = [&](const QString& name, const QColor& color) {
        const QRect full = list->visualItemRect(row(page, name));
        // Scan only the trailing status area so the per-process-hashed fallback feed monogram
        // icon on the left (which can land on amber or rose) is never mistaken for a status mark.
        const QRect statusArea = full.adjusted(full.width() / 2, 0, 0, 0);
        const QImage image = list->viewport()->grab(statusArea).toImage();
        return countColour(image, color);
    };
    CHECK(painted(QStringLiteral("once"), theme.star) == 0);
    CHECK(painted(QStringLiteral("twice"), theme.star) > 0);
    CHECK(painted(QStringLiteral("twice"), theme.danger) == 0);
    CHECK(painted(QStringLiteral("once"), theme.danger) == 0);
    CHECK(painted(QStringLiteral("off"), theme.danger) > 0);
}

// ---- (f)

TEST_CASE("at midnight yesterday's posts leave the Today view without a reload", "[feeds_list]") {
    World world;
    const qint64 feed = addFeed(world.storage, QStringLiteral("News"));
    const qint64 noon = noonToday();
    const qint64 early = addArticle(world.storage, feed, {QStringLiteral("today"), noon});
    const qint64 late =
        addArticle(world.storage, feed, {QStringLiteral("tonight"), noon + 13 * 3600});

    ui::ArticlePane pane(world.context());
    pane.resize(320, 600);
    pane.show();
    ui::ArticlePage page;
    page.scope = Scope::today();
    pane.showPage(page);
    auto* model = pane.findChild<ui::ArticleListModel*>();
    auto* tabs = pane.findChild<ui::TabStrip*>();
    REQUIRE(waitUntil([&] { return model->rowOf(early) >= 0 && model->rowOf(late) >= 0; }));
    CHECK(waitUntil([&] { return tabs->tabText(1) == QStringLiteral("Unread (2)"); }));
    settle(world.storage);

    QSignalSpy reset(model, &QAbstractItemModel::modelReset);
    QSignalSpy removed(model, &QAbstractItemModel::rowsRemoved);
    // The clock passes midnight; this is what the model's day timer then does.
    model->setClock([noon] { return noon + 14 * 3600; }, QTimeZone::systemTimeZone());
    model->regroup();

    CHECK(model->rowOf(early) == -1);
    CHECK(model->rowOf(late) >= 0);
    CHECK(removed.count() == 1);
    CHECK(reset.isEmpty());
    settle(world.storage);
}

TEST_CASE("Mark All Read and the unread count work in the Today view", "[feeds_list]") {
    World world;
    const qint64 feed = addFeed(world.storage, QStringLiteral("News"));
    addArticle(world.storage, feed, {QStringLiteral("today"), noonToday()});
    addArticle(world.storage, feed, {QStringLiteral("older"), noonToday() - 3 * 86400});

    ui::ArticlePane pane(world.context());
    pane.show();
    ui::ArticlePage page;
    page.scope = Scope::today();
    pane.showPage(page);
    auto* tabs = pane.findChild<ui::TabStrip*>();
    CHECK(waitUntil([&] { return tabs->tabText(1) == QStringLiteral("Unread (1)"); }));

    pane.markAllRead();
    CHECK(waitUntil([&] { return world.unread(Scope::all()) == 1; }));
    settle(world.storage);
    CHECK(test::countRows(world.storage,
                          "SELECT is_read FROM article WHERE title = 'older'")
          == 0);
}
