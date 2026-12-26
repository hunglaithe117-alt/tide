// T4.6: what "mark all read" and its undo change, that scrolling reads nothing, and that pruning
// old posts does not move the list under the reader.
#include <catch2/catch_test_macros.hpp>

#include <QDateTime>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTest>

#include "storage/repositories/transaction.h"
#include "services/article_actions.h"
#include "services/ingest_pipeline.h"
#include "services/retention_service.h"
#include "ui/app_context.h"
#include "ui/article_pane.h"
#include "ui/list/article_list_model.h"
#include "ui/list/article_list_view.h"
#include "ui/ui_test_support.h"

using namespace tide;
using test::addFeed;
using test::countRows;
using test::settle;
using test::waitUntil;
using Model = ui::ArticleListModel;

namespace {

qint64 noonToday() {
    return QDateTime(QDate::currentDate(), QTime(12, 0)).toSecsSinceEpoch();
}

struct World {
    test::StorageFixture storage;
    services::ArticleActions actions{storage.engine(), storage.settings()};

    ui::AppContext context() {
        ui::AppContext context;
        context.engine = &storage.engine();
        context.settings = &storage.settings();
        context.articleActions = &actions;
        return context;
    }

    // Posts a minute apart, going back from `newest`, in one command.
    void seed(qint64 feed, int count, qint64 newest, const QString& prefix) {
        storage.run([&](storage::StorageContext& context) {
            storage::Transaction transaction(context.db, "seed");
            storage::ArticleRepository repository(context.db);
            for (int i = 0; i < count; ++i) {
                storage::IngestArticle article;
                article.guid = article.hash = prefix + QString::number(i);
                article.title = QStringLiteral("%1 %2").arg(prefix).arg(i);
                article.publishedAt = newest - i * 60;
                storage::UpsertOutcome outcome;
                test::StorageFixture::check(
                    repository.upsert(feed, article, newest, 0, &outcome));
            }
            test::StorageFixture::check(transaction.commit());
            return true;
        });
    }

    int number(const QString& sql) {
        const QByteArray utf8 = sql.toUtf8();
        return countRows(storage, utf8.constData());
    }
};

struct Pane {
    explicit Pane(World& world) : pane(world.context()) {
        pane.resize(320, 600);
        pane.show();
        ui::ArticlePage page;
        page.scope = Scope::all();
        pane.showPage(page);
    }
    Model* model() { return pane.findChild<Model*>(); }
    ui::ArticleListView* view() { return pane.findChild<ui::ArticleListView*>(); }
    bool ready() {
        return waitUntil([this] {
            return model()->state() == Model::State::Ready && !model()->isEmpty();
        });
    }
    ui::ArticlePane pane;
};

}  // namespace

// ---- (a)

TEST_CASE("mark all read on 42 posts counts down and undo restores exactly those",
          "[read_undo]") {
    World world;
    const qint64 feed = addFeed(world.storage, QStringLiteral("News"));
    world.seed(feed, 42, noonToday(), QStringLiteral("new"));
    world.seed(feed, 3, noonToday() - 7200, QStringLiteral("old"));
    world.storage.run([](storage::StorageContext& context) {
        storage::Statement statement(
            context.db, "UPDATE article SET is_read = 1, read_at = 5 WHERE guid LIKE 'old%'", "old");
        bool row = false;
        test::StorageFixture::check(statement.step(&row));
        return true;
    });
    Pane pane(world);
    REQUIRE(pane.ready());
    QSignalSpy changed(&world.actions, &services::ArticleActions::readStateChanged);

    pane.pane.markAllRead();
    REQUIRE(waitUntil([&] { return changed.count() == 1; }));
    CHECK(changed.first().at(0).value<QVector<qint64>>().size() == 42);
    CHECK(world.number(QStringLiteral("SELECT COUNT(*) FROM article WHERE is_read = 1")) == 45);

    QPushButton* undo = nullptr;
    const auto button = [&](const QString& text) {
        for (QPushButton* candidate : pane.pane.findChildren<QPushButton*>()) {
            if (candidate->isVisible() && candidate->text() == text) return candidate;
        }
        return static_cast<QPushButton*>(nullptr);
    };
    REQUIRE(waitUntil([&] { return (undo = button(QStringLiteral("Undo (10)"))) != nullptr; }));
    CHECK(waitUntil([&] { return undo->text() == QStringLiteral("Undo (9)"); }, 3000));

    undo->click();
    REQUIRE(waitUntil([&] { return changed.count() == 2; }));
    CHECK(changed.last().at(0).value<QVector<qint64>>().size() == 42);
    CHECK(world.number(QStringLiteral("SELECT COUNT(*) FROM article WHERE guid LIKE 'new%' "
                                      "AND is_read = 0 AND read_at IS NULL"))
          == 42);
    CHECK(world.number(QStringLiteral("SELECT COUNT(*) FROM article WHERE guid LIKE 'old%' "
                                      "AND is_read = 1 AND read_at = 5"))
          == 3);
    settle(world.storage);
}

// ---- (b)

TEST_CASE("undo after an opened post and a fetch brings back only the opened one",
          "[read_undo]") {
    World world;
    const qint64 feed = addFeed(world.storage, QStringLiteral("News"));
    world.seed(feed, 2, noonToday() - 3600, QStringLiteral("seen"));
    services::IngestPipeline pipeline(world.storage.engine(), nullptr);
    const qint64 opened =
        world.number(QStringLiteral("SELECT id FROM article WHERE guid = 'seen0'"));
    QSignalSpy changed(&world.actions, &services::ArticleActions::readStateChanged);
    world.actions.markOpened(opened);
    REQUIRE(waitUntil([&] { return changed.count() == 1; }));

    QByteArray items;
    for (int i = 0; i < 5; ++i) {
        const QByteArray guid = "fresh" + QByteArray::number(i);
        items += "<item><guid>" + guid + "</guid><title>" + guid + "</title></item>";
    }
    services::IngestJob job;
    job.feed = world.storage.feed(feed);
    job.response.status = net::FetchStatus::Ok;
    job.response.httpStatus = 200;
    job.response.finalUrl = QUrl(job.feed.url);
    job.response.body = std::make_shared<const QByteArray>(
        "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>News</title>" + items
        + "</channel></rss>");
    job.startedAt = job.finishedAt = noonToday();
    const auto ingested = pipeline.ingest(job);
    REQUIRE(waitUntil([&] { return ingested.isFinished(); }));
    REQUIRE(ingested.result().ok);
    settle(world.storage);

    REQUIRE(world.actions.canUndo());
    world.actions.undo();
    REQUIRE(waitUntil([&] { return changed.count() == 2; }));

    CHECK(changed.last().at(0).value<QVector<qint64>>() == QVector<qint64>{opened});
    CHECK(world.number(QStringLiteral("SELECT COUNT(*) FROM article WHERE guid = 'seen0' "
                                      "AND is_read = 0 AND read_at IS NULL"))
          == 1);
    CHECK(world.number(QStringLiteral("SELECT COUNT(*) FROM article WHERE guid LIKE 'fresh%' "
                                      "AND is_read = 0 AND read_at IS NULL"))
          == 5);
    settle(world.storage);
}

// ---- (c)

TEST_CASE("scrolling through 500 posts marks none of them read", "[read_undo]") {
    World world;
    const qint64 feed = addFeed(world.storage, QStringLiteral("News"));
    world.seed(feed, 500, noonToday(), QStringLiteral("p"));
    Pane pane(world);
    REQUIRE(pane.ready());
    QScrollBar* bar = pane.view()->verticalScrollBar();

    // Down a screen at a time, loading further pages on the way, then back up.
    const auto last = [&] {
        const QModelIndex index = pane.view()->indexAt(
            QPoint(1, pane.view()->viewport()->height() - 1));
        return index.isValid() && index.row() == pane.model()->rowCount() - 1
               && !pane.model()->canFetchMore({}) && !pane.model()->isLoadingMore();
    };
    for (int screens = 0; screens < 500 && !last(); ++screens) {
        bar->setValue(bar->value() + bar->pageStep());
        QTest::mouseMove(pane.view()->viewport(), QPoint(100, 100 + screens % 7));
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        settle(world.storage);
    }
    REQUIRE(last());
    while (bar->value() > 0) {
        bar->setValue(bar->value() - bar->pageStep());
        QCoreApplication::processEvents();
    }
    QTest::qWait(400);  // Longer than the delay before a skimmed post opens.
    settle(world.storage);

    CHECK(pane.model()->rowCount() > 500);
    CHECK(world.number(QStringLiteral("SELECT COUNT(*) FROM article WHERE is_read = 0 "
                                      "AND read_at IS NULL"))
          == 500);
}

// ---- (d)

TEST_CASE("a second mark all read keeps the first and offers to undo the second", "[read_undo]") {
    World world;
    const qint64 first = addFeed(world.storage, QStringLiteral("First"));
    const qint64 second = addFeed(world.storage, QStringLiteral("Second"));
    world.seed(first, 3, noonToday(), QStringLiteral("a"));
    world.seed(second, 4, noonToday(), QStringLiteral("b"));
    QSignalSpy offered(&world.actions, &services::ArticleActions::undoAvailable);
    QSignalSpy ended(&world.actions, &services::ArticleActions::undoEnded);
    QSignalSpy changed(&world.actions, &services::ArticleActions::readStateChanged);

    world.actions.markScopeRead(Scope::feed(first));
    REQUIRE(waitUntil([&] { return offered.count() == 1; }));
    world.actions.markScopeRead(Scope::feed(second));
    REQUIRE(waitUntil([&] { return offered.count() == 2; }));
    CHECK(ended.count() == 1);
    CHECK(offered.last().at(1).toInt() == 4);
    CHECK(offered.last().at(2).toInt() == services::ArticleActions::kUndoWindowMs);

    world.actions.undo();
    REQUIRE(waitUntil([&] { return changed.count() == 3; }));
    world.actions.undo();  // Nothing is left to take back.
    settle(world.storage);
    CHECK_FALSE(world.actions.canUndo());
    CHECK(world.number(QStringLiteral("SELECT COUNT(*) FROM article WHERE is_read = 1 "
                                      "AND guid LIKE 'a%'"))
          == 3);
    CHECK(world.number(QStringLiteral("SELECT COUNT(*) FROM article WHERE is_read = 0 "
                                      "AND guid LIKE 'b%'"))
          == 4);
}

// ---- (e)

TEST_CASE("pruning old posts takes only eligible ones and leaves the list where it is",
          "[read_undo]") {
    World world;
    const qint64 feed = addFeed(world.storage, QStringLiteral("News"));
    const qint64 old = noonToday() - 90 * 86400;
    world.seed(feed, 120, old, QStringLiteral("p"));
    world.storage.run([](storage::StorageContext& context) {
        for (const char* sql : {"UPDATE article SET is_read = 1, read_at = published_at",
                                "UPDATE article SET is_starred = 1 WHERE guid = 'p110'"}) {
            storage::Statement statement(context.db, sql, "prepare");
            bool row = false;
            test::StorageFixture::check(statement.step(&row));
        }
        return true;
    });
    Pane pane(world);
    REQUIRE(pane.ready());
    ui::ArticleListView* view = pane.view();
    view->scrollTo(pane.model()->index(pane.model()->nextArticle(20, 1)),
                   QAbstractItemView::PositionAtTop);
    settle(world.storage);
    const auto atMiddle = [&] {
        const QModelIndex index = view->indexAt(QPoint(5, view->viewport()->height() / 2));
        const ui::ArticleRow* row = pane.model()->articleAt(index.row());
        return std::pair<qint64, int>{row != nullptr ? row->item.id : 0,
                                      view->visualRect(index).top()};
    };
    const auto before = atMiddle();
    REQUIRE(before.first != 0);

    services::RetentionService retention(world.storage.engine());
    services::RetentionPolicy policy;
    policy.perFeedDefault = 60;
    const auto report = retention.run(policy);
    REQUIRE(waitUntil([&] { return report.isFinished(); }));
    REQUIRE(waitUntil([&] { return world.number(QStringLiteral(
                                       "SELECT COUNT(*) FROM article")) <= 61; }));
    settle(world.storage);
    QTest::qWait(50);

    CHECK(world.number(QStringLiteral("SELECT COUNT(*) FROM article WHERE is_starred = 1")) == 1);
    CHECK(world.number(QStringLiteral("SELECT COUNT(*) FROM article WHERE guid = 'p119'")) == 0);
    CHECK(world.number(QStringLiteral("SELECT COUNT(*) FROM article WHERE guid = 'p0'")) == 1);
    CHECK(pane.model()->rowOf(before.first) >= 0);
    CHECK(atMiddle() == before);
}
