// T4.3: first page and frame times on a large library, paging while posts arrive, and the signals
// a single arrival or a prune makes.
#include <catch2/catch_test_macros.hpp>

#include <QDateTime>
#include <QElapsedTimer>
#include <QImage>
#include <QScrollBar>
#include <QSet>
#include <QSignalSpy>
#include <QTest>
#include <QTimeZone>

#include <algorithm>

#include "storage/repositories/transaction.h"
#include "services/article_actions.h"
#include "ui/list/article_delegate.h"
#include "ui/list/article_list_model.h"
#include "ui/list/article_list_view.h"
#include "ui/ui_test_support.h"

using namespace tide;
using test::addArticle;
using test::addFeed;
using test::settle;
using test::StorageFixture;
using test::waitUntil;
using Model = ui::ArticleListModel;

namespace {

qint64 at(int year, int month, int day, int hour = 12) {
    return QDateTime(QDate(year, month, day), QTime(hour, 0), QTimeZone::utc())
        .toSecsSinceEpoch();
}

const qint64 kNow = at(2026, 6, 15);

// `count` posts, a minute apart, going back from `newest`. One command, so that seeding is quick.
void seed(StorageFixture& storage, qint64 feed, int count, qint64 newest) {
    storage.run([&](storage::StorageContext& context) {
        storage::Transaction transaction(context.db, "seed");
        storage::ArticleRepository repository(context.db);
        for (int i = 0; i < count; ++i) {
            storage::IngestArticle article;
            article.guid = article.hash = QStringLiteral("a%1").arg(i);
            article.title = QStringLiteral("Story %1 about the tides and what follows them").arg(i);
            article.contentText = article.summary =
                QStringLiteral("The first words of story %1, which go on for a while and then "
                               "some more so that two lines are needed.")
                    .arg(i);
            article.publishedAt = newest - i * 60;
            storage::UpsertOutcome outcome;
            StorageFixture::check(repository.upsert(feed, article, kNow, 0, &outcome));
        }
        StorageFixture::check(transaction.commit());
        return true;
    });
}

// The ids of every visible post, newest first, by a direct query.
QVector<qint64> allIds(StorageFixture& storage) {
    return storage.run([](storage::StorageContext& context) {
        storage::Statement statement(
            context.db,
            "SELECT id FROM article WHERE is_hidden = 0 ORDER BY published_at DESC, id DESC",
            "ids");
        QVector<qint64> ids;
        bool more = false;
        for (;;) {
            StorageFixture::check(statement.step(&more));
            if (!more) return ids;
            ids.append(statement.integer64(0));
        }
    });
}

QVector<qint64> loadedIds(const Model& model) {
    QVector<qint64> ids;
    for (int row = 0; row < model.rowCount(); ++row) {
        if (const ui::ArticleRow* article = model.articleAt(row)) ids.append(article->item.id);
    }
    return ids;
}

struct Screen {
    StorageFixture storage;
    services::ArticleActions actions{storage.engine(), storage.settings()};
    Model model{storage.engine()};
    ui::ArticleDelegate delegate{nullptr, nullptr, nullptr};
    ui::ArticleListView view{model, delegate, nullptr};
    qint64 feed = addFeed(storage, QStringLiteral("Big"));

    Screen() { model.setClock([] { return kNow; }, QTimeZone::utc()); }

    bool load() {
        model.setQuery({});
        return waitUntil([this] { return model.state() == Model::State::Ready; });
    }
    bool more() {
        if (!waitUntil([this] { return model.canFetchMore({}); })) return false;
        const int before = model.rowCount();
        model.fetchMore({});
        return waitUntil([this, before] {
            return model.rowCount() > before && !model.isLoadingMore();
        });
    }
};

}  // namespace

// ---- (a)

TEST_CASE("the first page of 200 is loaded and painted within 50 ms on 5 000 posts",
          "[article_model]") {
    Screen screen;
    seed(screen.storage, screen.feed, 5000, kNow);
    screen.view.resize(320, 900);
    screen.view.show();
    settle(screen.storage);

    QElapsedTimer timer;
    timer.start();
    screen.model.setQuery({});
    while (screen.model.state() != Model::State::Ready && timer.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
    }
    const QImage frame = screen.view.viewport()->grab().toImage();
    const double ms = timer.nsecsElapsed() / 1e6;

    REQUIRE(screen.model.state() == Model::State::Ready);
    REQUIRE(screen.model.rowCount() >= Model::kPageSize);
    CHECK_FALSE(frame.isNull());
    INFO("first page in " << ms << " ms");
    CHECK(ms < 50.0 * test::kTimeScale);
    settle(screen.storage);
}

// ---- A changed date moves the row (05 §3.1)

TEST_CASE("a post whose date changes is moved, not taken out, and stays selected",
          "[article_model]") {
    Screen screen;
    seed(screen.storage, screen.feed, 6, at(2026, 6, 15, 11));
    REQUIRE(screen.load());
    screen.view.resize(320, 900);
    screen.view.show();
    settle(screen.storage);

    const QVector<qint64> ids = loadedIds(screen.model);
    const qint64 top = ids.at(0);
    screen.view.selectArticle(top);
    REQUIRE(screen.view.currentArticleId() == top);

    QSignalSpy moved(&screen.model, &QAbstractItemModel::rowsMoved);
    QSignalSpy inserted(&screen.model, &QAbstractItemModel::rowsInserted);
    QSignalSpy removed(&screen.model, &QAbstractItemModel::rowsRemoved);
    const auto redate = [&](qint64 id, qint64 publishedAt) {
        screen.storage.run([&](storage::StorageContext& context) {
            storage::Statement statement(
                context.db, "UPDATE article SET published_at = ?1 WHERE id = ?2", "redate");
            StorageFixture::check(statement.bind(1, publishedAt));
            StorageFixture::check(statement.bind(2, id));
            bool row = false;
            StorageFixture::check(statement.step(&row));
            return true;
        });
        emit screen.storage.engine().storageSignals()->articlesChanged({id});
    };
    const auto shape = [&] {
        QStringList rows;
        for (int row = 0; row < screen.model.rowCount(); ++row) {
            const ui::ArticleRow* article = screen.model.articleAt(row);
            rows << (article ? QString::number(ids.indexOf(article->item.id))
                             : QStringLiteral("#"));
        }
        return rows.join(QLatin1Char(' '));
    };
    const auto heightsMatch = [&] {
        for (int row = 1; row < screen.model.rowCount(); ++row) {
            const QRect above = screen.view.visualRect(screen.model.index(row - 1));
            const QRect here = screen.view.visualRect(screen.model.index(row));
            const bool header = screen.model.articleAt(row) == nullptr;
            if (here.top() != above.bottom() + 1) return false;
            if (header != (here.height() == ui::ArticleDelegate::kHeaderHeight)) return false;
        }
        return true;
    };

    // Within its day.
    redate(top, at(2026, 6, 15, 11) - 150);
    REQUIRE(waitUntil([&] { return moved.count() == 1; }));
    CHECK(shape() == QStringLiteral("# 1 2 0 3 4 5"));
    CHECK(inserted.isEmpty());
    CHECK(removed.isEmpty());

    // To another day: one heading arrives and the row still only moves.
    redate(top, at(2026, 6, 14));
    REQUIRE(waitUntil([&] { return moved.count() == 2; }));
    CHECK(shape() == QStringLiteral("# 1 2 3 4 5 # 0"));
    CHECK(inserted.count() == 1);
    CHECK(removed.isEmpty());
    CHECK(screen.view.currentArticleId() == top);
    QCoreApplication::processEvents();
    CHECK(heightsMatch());

    // And back to the top: the heading it leaves empty goes.
    redate(top, at(2026, 6, 15, 11) + 60);
    REQUIRE(waitUntil([&] { return moved.count() == 3; }));
    CHECK(shape() == QStringLiteral("# 0 1 2 3 4 5"));
    CHECK(removed.count() == 1);
    CHECK(screen.view.currentArticleId() == top);
    QCoreApplication::processEvents();
    CHECK(heightsMatch());
    settle(screen.storage);
}

// ---- (b)

TEST_CASE("ten pages load without a repeat or a gap while posts arrive", "[article_model]") {
    Screen screen;
    const int pages = 10;
    seed(screen.storage, screen.feed, pages * Model::kPageSize - 40, kNow - 3600);
    REQUIRE(screen.load());

    int arrivals = 0;
    for (int page = 1; page < pages; ++page) {
        // Newer than everything, among the loaded posts, and in a page not read yet.
        for (const qint64 published :
             {kNow - arrivals, kNow - 3600 - 90 - arrivals,
              kNow - 3600 - (page * Model::kPageSize + 50) * 60 - 30}) {
            test::ArticleSeed post;
            post.title = QStringLiteral("arrival %1").arg(arrivals++);
            post.publishedAt = published;
            addArticle(screen.storage, screen.feed, post, true);
        }
        settle(screen.storage);
        INFO("page " << page);
        REQUIRE(screen.more());
    }
    settle(screen.storage);
    for (int guard = 0; guard < 3 && screen.model.canFetchMore({}); ++guard) {
        REQUIRE(screen.more());
    }
    REQUIRE_FALSE(screen.model.canFetchMore({}));

    const QVector<qint64> loaded = loadedIds(screen.model);
    CHECK(loaded.size() == pages * Model::kPageSize - 40 + arrivals);
    CHECK(QSet<qint64>(loaded.cbegin(), loaded.cend()).size() == loaded.size());
    CHECK(loaded == allIds(screen.storage));
}

// ---- (c), (e)

TEST_CASE("one newer post is one insert at the top, three pruned posts are one removal",
          "[article_model]") {
    Screen screen;
    seed(screen.storage, screen.feed, 20, at(2026, 6, 14, 18));
    REQUIRE(screen.load());
    settle(screen.storage);
    QSignalSpy inserted(&screen.model, &QAbstractItemModel::rowsInserted);
    QSignalSpy removed(&screen.model, &QAbstractItemModel::rowsRemoved);
    QSignalSpy reset(&screen.model, &QAbstractItemModel::modelReset);
    const auto range = [](const QSignalSpy& spy, qsizetype i) {
        return std::pair<int, int>{spy.at(i).at(1).toInt(), spy.at(i).at(2).toInt()};
    };

    // Same day: it goes under the heading, above the post that was first.
    test::ArticleSeed post;
    post.title = QStringLiteral("newest");
    post.publishedAt = at(2026, 6, 14, 19);
    const qint64 newest = addArticle(screen.storage, screen.feed, post, true);
    REQUIRE(waitUntil([&] { return screen.model.rowOf(newest) >= 0; }));
    settle(screen.storage);
    REQUIRE(inserted.count() == 1);
    CHECK(range(inserted, 0) == std::pair<int, int>{1, 1});
    CHECK(screen.model.rowOf(newest) == 1);
    CHECK(screen.model.nextArticle(-1, 1) == 1);

    // A new day: its heading and the post arrive together at row 0.
    inserted.clear();
    post.title = QStringLiteral("tomorrow");
    post.publishedAt = kNow - 60;
    const qint64 tomorrow = addArticle(screen.storage, screen.feed, post, true);
    REQUIRE(waitUntil([&] { return screen.model.rowOf(tomorrow) >= 0; }));
    settle(screen.storage);
    REQUIRE(inserted.count() == 1);
    CHECK(range(inserted, 0).first == 0);
    CHECK(screen.model.nextArticle(-1, 1) == screen.model.rowOf(tomorrow));

    // The three oldest are pruned in one command.
    const QVector<qint64> ids = loadedIds(screen.model);
    const QVector<qint64> oldest = ids.mid(ids.size() - 3);
    const int first = screen.model.rowOf(oldest.first());
    const int last = screen.model.rowOf(oldest.last());
    REQUIRE(last == first + 2);
    REQUIRE(last == screen.model.rowCount() - 1);
    screen.storage.run([&](storage::StorageContext& context) {
        for (const qint64 id : oldest) {
            storage::Statement statement(context.db, "DELETE FROM article WHERE id = ?1", "prune");
            StorageFixture::check(statement.bind(1, id));
            bool row = false;
            StorageFixture::check(statement.step(&row));
        }
        context.deltas.removed(oldest);
        return true;
    });
    REQUIRE(waitUntil([&] { return screen.model.rowOf(oldest.first()) < 0; }));
    settle(screen.storage);
    REQUIRE(removed.count() == 1);
    CHECK(range(removed, 0) == std::pair<int, int>{first, last});
    CHECK(reset.isEmpty());
    CHECK(loadedIds(screen.model) == ids.mid(0, ids.size() - 3));
}

// ---- (f)

TEST_CASE("scrolling 10 000 posts paints a viewport of 15 rows within 16 ms a frame",
          "[article_delegate]") {
    Screen screen;
    const int total = 10'000;
    seed(screen.storage, screen.feed, total, kNow);
    screen.view.resize(320, 600);
    screen.view.show();
    REQUIRE(screen.load());
    // The view asks for pages by itself too, so this only waits and helps along.
    REQUIRE(waitUntil(
        [&] {
            if (screen.model.canFetchMore({})) screen.model.fetchMore({});
            return !screen.model.canFetchMore({}) && !screen.model.isLoadingMore();
        },
        60'000));
    REQUIRE(loadedIds(screen.model).size() == total);
    settle(screen.storage);
    screen.view.doItemsLayout();

    // Tall enough for 15 rows of the default style.
    const int rowHeight = screen.delegate.rowHeight(screen.model.row(screen.model.nextArticle(-1, 1)));
    screen.view.resize(320, 15 * rowHeight);
    QCoreApplication::processEvents();
    REQUIRE(screen.view.viewport()->height() >= 14 * rowHeight);

    QImage target(screen.view.viewport()->size(), QImage::Format_ARGB32_Premultiplied);
    QScrollBar* bar = screen.view.verticalScrollBar();
    REQUIRE(bar->maximum() > 0);
    screen.view.viewport()->render(&target);  // Fonts load on the first paint.

    const int frames = 600;
    QVector<double> times;
    times.reserve(frames + 1);
    for (int i = 0; i <= frames; ++i) {
        QElapsedTimer timer;
        timer.start();
        bar->setValue(static_cast<int>(qint64{bar->maximum()} * i / frames));
        screen.view.viewport()->render(&target);
        times.append(timer.nsecsElapsed() / 1e6);
    }
    std::sort(times.begin(), times.end());
    const double median = times.at(times.size() / 2);
    const double p99 = times.at(times.size() * 99 / 100);
    INFO("frames: median " << median << " ms, p99 " << p99 << " ms, worst " << times.last()
                           << " ms");
    CHECK(median < 16.0 * test::kTimeScale);
    CHECK(p99 < 32.0 * test::kTimeScale);
}
