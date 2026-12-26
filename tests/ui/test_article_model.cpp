// ArticleListModel: paging, scopes, headings, live changes and duplicate grouping.
#include <catch2/catch_test_macros.hpp>

#include <QAbstractItemModelTester>
#include <QDateTime>
#include <QLocale>
#include <QMimeData>
#include <QPersistentModelIndex>
#include <QSet>
#include <QSignalSpy>

#include "core/search_query.h"
#include "services/article_actions.h"
#include "storage/storage_engine.h"
#include "ui/list/article_list_model.h"
#include "ui/ui_test_support.h"

using namespace tide;
using test::addArticle;
using test::addFeed;
using test::settle;
using test::StorageFixture;
using test::waitUntil;
using Model = ui::ArticleListModel;

namespace {

qint64 at(int year, int month, int day, int hour = 12, int minute = 0) {
    return QDateTime(QDate(year, month, day), QTime(hour, minute), QTimeZone::utc())
        .toSecsSinceEpoch();
}

// "Now" of every test: 15 June 2026, noon UTC.
const qint64 kNow = at(2026, 6, 15);

struct Fixture {
    StorageFixture storage;
    services::ArticleActions actions{storage.engine(), storage.settings()};
    Model model{storage.engine()};
    // Checks the model's consistency on every signal. It also fetches pages on its own, so the
    // tests of paging drop it.
    std::unique_ptr<QAbstractItemModelTester> tester = std::make_unique<QAbstractItemModelTester>(
        &model, QAbstractItemModelTester::FailureReportingMode::Fatal);
    qint64 now = kNow;

    Fixture() {
        model.setClock([this] { return now; }, QTimeZone::utc());
    }

    bool load(const ui::ListQuery& query = {}) {
        model.setQuery(query);
        return waitUntil([this] { return model.state() != Model::State::Loading; })
            && model.state() == Model::State::Ready;
    }

    qint64 add(qint64 feed, const QString& title, qint64 publishedAt, const QString& hash = {},
               bool announce = false) {
        test::ArticleSeed seed;
        seed.title = title;
        seed.publishedAt = publishedAt;
        seed.hash = hash;
        return addArticle(storage, feed, seed, announce);
    }

    void sql(const char* text, qint64 first, qint64 second, qint64 changed, bool removed = false) {
        storage.run([&](storage::StorageContext& context) {
            storage::Statement statement(context.db, text, "test write");
            StorageFixture::check(statement.bind(1, first));
            if (second >= 0) StorageFixture::check(statement.bind(2, second));
            bool row = false;
            StorageFixture::check(statement.step(&row));
            if (removed) context.deltas.removed({changed});
            else context.deltas.updated({changed});
            return true;
        });
    }

    void remove(qint64 id) { sql("DELETE FROM article WHERE id = ?1", id, -1, id, true); }
    void redate(qint64 id, qint64 publishedAt) {
        sql("UPDATE article SET published_at = ?1 WHERE id = ?2", publishedAt, id, id);
    }

    // Headings as "# label", articles by title, expanded copies as "+ feed title".
    QStringList rows() const {
        QStringList out;
        for (int row = 0; row < model.rowCount(); ++row) {
            if (const ui::ArticleRow* article = model.articleAt(row)) {
                out << (article->isDuplicate
                            ? QStringLiteral("+ ") + article->item.feedTitle
                            : article->item.title);
            } else {
                out << QStringLiteral("# ") + std::get<ui::DateHeaderRow>(model.row(row)).group.label;
            }
        }
        return out;
    }

    QStringList titles() const {
        QStringList out;
        for (int row = 0; row < model.rowCount(); ++row) {
            if (const ui::ArticleRow* article = model.articleAt(row)) out << article->item.title;
        }
        return out;
    }

    int countOf(qint64 id) const {
        const ui::ArticleRow* article = model.articleAt(model.rowOf(id));
        return article ? article->item.duplicateCount : -1;
    }
};

QString dayLabel(const QDate& day) {
    return QLocale().toString(day, QStringLiteral("ddd, d MMM"));
}

}  // namespace

// ---- Paging and headings

TEST_CASE("the list loads page by page, newest first, without repeats", "[article_model]") {
    Fixture f;
    f.tester.reset();
    const qint64 feed = addFeed(f.storage, QStringLiteral("Big"));
    const int total = 2 * Model::kPageSize + 50;
    f.storage.run([&](storage::StorageContext& context) {
        storage::ArticleRepository repository(context.db);
        for (int i = 0; i < total; ++i) {
            storage::IngestArticle article;
            article.guid = article.title = article.hash = QStringLiteral("a%1").arg(i);
            article.publishedAt = kNow - i;
            storage::UpsertOutcome outcome;
            StorageFixture::check(repository.upsert(feed, article, kNow, 0, &outcome));
        }
        return true;
    });

    REQUIRE(f.load());
    REQUIRE(f.model.rowCount() == Model::kPageSize + 1);  // One heading: all from today.
    REQUIRE(f.model.canFetchMore({}));

    f.model.fetchMore({});
    CHECK_FALSE(f.model.canFetchMore({}));  // Not twice for the same page.
    f.model.fetchMore({});
    REQUIRE(waitUntil([&] { return f.model.rowCount() == 2 * Model::kPageSize + 1; }));
    REQUIRE(waitUntil([&] { return f.model.canFetchMore({}); }));
    f.model.fetchMore({});
    REQUIRE(waitUntil([&] { return f.model.rowCount() == total + 1; }));
    settle(f.storage);
    CHECK_FALSE(f.model.canFetchMore({}));

    QStringList expected;
    for (int i = 0; i < total; ++i) expected << QStringLiteral("a%1").arg(i);
    CHECK(f.titles() == expected);
    for (int row = 1; row < f.model.rowCount(); ++row) {
        REQUIRE(f.model.rowOf(f.model.articleAt(row)->item.id) == row);
    }
    CHECK(f.model.headerRowFor(total) == 0);
    CHECK(f.model.nextArticle(-1, 1) == 1);
    CHECK(f.model.nextArticle(total, 1) == -1);
    CHECK(f.model.nextArticle(1, -1) == -1);
}

TEST_CASE("headings are per day for a month, then per year, and follow the clock",
          "[article_model]") {
    Fixture f;
    const qint64 feed = addFeed(f.storage, QStringLiteral("News"));
    f.add(feed, QStringLiteral("future"), kNow + 3 * 86400);  // A feed's clock runs ahead.
    const qint64 today = f.add(feed, QStringLiteral("today"), at(2026, 6, 15, 1));
    f.add(feed, QStringLiteral("yesterday"), at(2026, 6, 14, 23, 59));
    f.add(feed, QStringLiteral("this month"), at(2026, 6, 1));
    f.add(feed, QStringLiteral("spring"), at(2026, 3, 1));
    f.add(feed, QStringLiteral("winter"), at(2026, 1, 2));
    f.add(feed, QStringLiteral("last year"), at(2025, 12, 31));

    REQUIRE(f.load());
    CHECK(f.rows()
          == QStringList{"# Today", "future", "today", "# Yesterday", "yesterday",
                         "# " + dayLabel(QDate(2026, 6, 1)), "this month", "# Earlier in 2026",
                         "spring", "winter", "# 2025", "last year"});

    const int header = 0;
    CHECK(f.model.data(f.model.index(header), Model::IsHeaderRole).toBool());
    CHECK(f.model.data(f.model.index(header), Model::ArticleIdRole).toLongLong() == 0);
    CHECK(f.model.data(f.model.index(header), Qt::DisplayRole).toString() == "Today");
    CHECK_FALSE(f.model.flags(f.model.index(header)).testFlag(Qt::ItemIsSelectable));
    CHECK(f.model.flags(f.model.index(1)).testFlag(Qt::ItemIsSelectable));

    // Midnight passes: the rows move under new headings and a held index follows its article.
    const QPersistentModelIndex held = f.model.index(f.model.rowOf(today));
    QSignalSpy patched(&f.model, &Model::patched);
    f.now = at(2026, 6, 16, 0, 5);
    f.model.regroup();
    CHECK(patched.count() == 1);
    REQUIRE(held.isValid());
    CHECK(held.data(Model::ArticleIdRole).toLongLong() == today);
    CHECK(f.rows().mid(0, 5)
          == QStringList{"# Today", "future", "# Yesterday", "today",
                         "# " + dayLabel(QDate(2026, 6, 14))});
}

TEST_CASE("oldest first turns the order around", "[article_model]") {
    Fixture f;
    const qint64 feed = addFeed(f.storage, QStringLiteral("News"));
    f.add(feed, QStringLiteral("new"), kNow - 10);
    f.add(feed, QStringLiteral("old"), at(2025, 1, 1));
    ui::ListQuery query;
    query.sort = SortOrder::PublishedAsc;
    REQUIRE(f.load(query));
    CHECK(f.rows() == QStringList{"# 2025", "old", "# Today", "new"});

    // An arrival lands where this order puts it.
    f.add(feed, QStringLiteral("middle"), at(2025, 7, 1), {}, true);
    CHECK(waitUntil([&] { return f.titles() == QStringList{"old", "middle", "new"}; }));
    CHECK(f.rows() == QStringList{"# 2025", "old", "middle", "# Today", "new"});
}

// ---- Scopes

TEST_CASE("each scope and filter shows its own articles and never hidden ones", "[article_model]") {
    Fixture f;
    const qint64 parent = test::addFolder(f.storage, QStringLiteral("Parent"));
    const qint64 child = test::addFolder(f.storage, QStringLiteral("Child"), parent);
    const qint64 inParent = addFeed(f.storage, QStringLiteral("In parent"), parent);
    const qint64 inChild = addFeed(f.storage, QStringLiteral("In child"), child);
    const qint64 loose = addFeed(f.storage, QStringLiteral("Loose"));

    const qint64 a = f.add(inParent, QStringLiteral("alpha"), kNow - 100);
    const qint64 b = f.add(inChild, QStringLiteral("bravo needle"), kNow - 200);
    const qint64 c = f.add(loose, QStringLiteral("charlie"), at(2026, 6, 10));
    test::ArticleSeed hidden;
    hidden.title = QStringLiteral("hidden needle");
    hidden.publishedAt = kNow;
    hidden.hidden = true;
    addArticle(f.storage, loose, hidden);
    f.actions.markRead({a});
    f.actions.setStarred(c, true);
    const qint64 tag = test::addTag(f.storage, QStringLiteral("keep"));
    test::attachTag(f.storage, b, tag);
    settle(f.storage);

    const auto titlesFor = [&](const Scope& scope, const storage::PageFilter& filter = {}) {
        ui::ListQuery query;
        query.scope = scope;
        query.filter = filter;
        if (scope.kind == Scope::Kind::Search) query.sort = SortOrder::RelevanceAsc;
        REQUIRE(f.load(query));
        return f.titles();
    };
    CHECK(titlesFor(Scope::all()) == QStringList{"alpha", "bravo needle", "charlie"});
    CHECK(titlesFor(Scope::unread()) == QStringList{"bravo needle", "charlie"});
    CHECK(titlesFor(Scope::starred()) == QStringList{"charlie"});
    CHECK(titlesFor(Scope::today()) == QStringList{"alpha", "bravo needle"});
    CHECK(titlesFor(Scope::feed(inChild)) == QStringList{"bravo needle"});
    CHECK(titlesFor(Scope::folder(parent, true)) == QStringList{"alpha", "bravo needle"});
    CHECK(titlesFor(Scope::folder(parent, false)) == QStringList{"alpha"});
    CHECK(titlesFor(Scope::tag(tag)) == QStringList{"bravo needle"});

    CHECK(titlesFor(Scope::search(core::quoteFtsTerm(QStringLiteral("needle"))))
          == QStringList{"bravo needle"});
    CHECK(f.rows() == QStringList{"# Best matches", "bravo needle"});

    storage::PageFilter unread;
    unread.unreadOnly = true;
    CHECK(titlesFor(Scope::folder(parent, true), unread) == QStringList{"bravo needle"});
    storage::PageFilter starred;
    starred.starredOnly = true;
    CHECK(titlesFor(Scope::all(), starred) == QStringList{"charlie"});
}

TEST_CASE("an empty view is ready, a broken query has failed and can be left", "[article_model]") {
    Fixture f;
    QSignalSpy states(&f.model, &Model::stateChanged);
    CHECK(f.model.state() == Model::State::Idle);
    REQUIRE(f.load());
    CHECK(f.model.isEmpty());
    CHECK(states.count() == 2);  // Loading, then Ready.

    // With nothing stored SQLite never evaluates the expression.
    f.add(addFeed(f.storage, QStringLiteral("News")), QStringLiteral("a"), kNow - 10);
    ui::ListQuery broken;
    broken.scope = Scope::search(QStringLiteral("\""));
    CHECK_FALSE(f.load(broken));
    CHECK(f.model.state() == Model::State::Failed);
    CHECK_FALSE(f.model.error().isEmpty());
    CHECK_FALSE(f.model.canFetchMore({}));

    CHECK(f.load());
    CHECK(f.model.error().isEmpty());
}

TEST_CASE("only the newest query fills the list", "[article_model]") {
    Fixture f;
    const qint64 feed = addFeed(f.storage, QStringLiteral("News"));
    f.add(feed, QStringLiteral("plain"), kNow - 10);
    const qint64 starred = f.add(feed, QStringLiteral("starred"), kNow - 20);
    f.actions.setStarred(starred, true);
    settle(f.storage);

    ui::ListQuery all;
    ui::ListQuery onlyStarred;
    onlyStarred.scope = Scope::starred();
    f.model.setQuery(all);
    f.model.setQuery(onlyStarred);
    REQUIRE(waitUntil([&] { return f.model.state() == Model::State::Ready; }));
    settle(f.storage);
    CHECK(f.titles() == QStringList{"starred"});
}

// ---- Changes while the list is open

TEST_CASE("read, star, note and tag changes patch rows in place", "[article_model]") {
    Fixture f;
    const qint64 feed = addFeed(f.storage, QStringLiteral("News"));
    const qint64 a = f.add(feed, QStringLiteral("a"), kNow - 10);
    const qint64 b = f.add(feed, QStringLiteral("b"), kNow - 20);
    ui::ListQuery unread;
    unread.scope = Scope::unread();
    REQUIRE(f.load(unread));
    const QModelIndex first = f.model.index(f.model.rowOf(a));

    QSignalSpy changed(&f.model, &QAbstractItemModel::dataChanged);
    QSignalSpy reset(&f.model, &QAbstractItemModel::modelReset);
    f.actions.toggleStar(a);
    REQUIRE(waitUntil([&] { return first.data(Model::IsStarredRole).toBool(); }));
    REQUIRE(changed.count() == 1);
    CHECK(changed.at(0).at(2).value<QList<int>>() == QList<int>{Model::IsStarredRole});

    // Read articles stay in the Unread view until it is loaded again.
    changed.clear();
    f.actions.markRead({a, b});
    REQUIRE(waitUntil([&] {
        return first.data(Model::IsReadRole).toBool()
            && f.model.data(f.model.index(f.model.rowOf(b)), Model::IsReadRole).toBool();
    }));
    CHECK(f.titles() == QStringList{"a", "b"});
    REQUIRE(changed.count() == 1);  // One signal for the run of both rows.

    f.actions.addTagNamed({a}, QStringLiteral("later"));
    REQUIRE(waitUntil([&] { return first.data(Model::HasTagsRole).toBool(); }));
    CHECK_FALSE(f.model.data(f.model.index(f.model.rowOf(b)), Model::HasTagsRole).toBool());

    f.storage.run([&](storage::StorageContext& context) {
        StorageFixture::check(
            storage::ArticleRepository(context.db).setNote(b, QStringLiteral("remember")));
        context.deltas.updated({b});
        return true;
    });
    CHECK(waitUntil(
        [&] { return f.model.data(f.model.index(f.model.rowOf(b)), Model::HasNoteRole).toBool(); }));
    CHECK(reset.isEmpty());

    f.model.reload();
    REQUIRE(waitUntil([&] { return f.model.state() == Model::State::Ready; }));
    CHECK(f.model.isEmpty());
}

TEST_CASE("mark all read reaches every loaded row", "[article_model]") {
    Fixture f;
    const qint64 feed = addFeed(f.storage, QStringLiteral("News"));
    f.add(feed, QStringLiteral("a"), kNow - 10);
    f.add(feed, QStringLiteral("b"), at(2026, 6, 14));
    REQUIRE(f.load());
    f.actions.markScopeRead(Scope::all());
    CHECK(waitUntil([&] {
        for (int row = 0; row < f.model.rowCount(); ++row) {
            const ui::ArticleRow* article = f.model.articleAt(row);
            if (article && !article->item.isRead) return false;
        }
        return true;
    }));
}

TEST_CASE("arrivals go to their place and a star makes an article join its view",
          "[article_model]") {
    Fixture f;
    const qint64 feed = addFeed(f.storage, QStringLiteral("News"));
    f.add(feed, QStringLiteral("ten"), at(2026, 6, 15, 10));
    f.add(feed, QStringLiteral("eight"), at(2026, 6, 15, 8));
    REQUIRE(f.load());

    f.add(feed, QStringLiteral("eleven"), at(2026, 6, 15, 11), {}, true);
    f.add(feed, QStringLiteral("nine"), at(2026, 6, 15, 9), {}, true);
    f.add(feed, QStringLiteral("old"), at(2025, 2, 2), {}, true);
    f.add(feed, QStringLiteral("yesterday"), at(2026, 6, 14), {}, true);
    REQUIRE(waitUntil([&] { return f.titles().size() == 6; }));
    CHECK(f.rows()
          == QStringList{"# Today", "eleven", "ten", "nine", "eight", "# Yesterday", "yesterday",
                         "# 2025", "old"});

    ui::ListQuery starred;
    starred.scope = Scope::starred();
    REQUIRE(f.load(starred));
    REQUIRE(f.model.isEmpty());
    const qint64 later = f.add(feed, QStringLiteral("later star"), kNow - 5);
    f.actions.setStarred(later, true);
    CHECK(waitUntil([&] { return f.titles() == QStringList{"later star"}; }));
}

TEST_CASE("an arrival below the loaded pages waits for its page", "[article_model]") {
    Fixture f;
    f.tester.reset();
    const qint64 feed = addFeed(f.storage, QStringLiteral("News"));
    for (int i = 0; i < Model::kPageSize + 5; ++i) {
        f.add(feed, QStringLiteral("a%1").arg(i), kNow - 100 - i);
    }
    REQUIRE(f.load());
    f.add(feed, QStringLiteral("very old"), at(2024, 1, 1), {}, true);
    f.add(feed, QStringLiteral("brand new"), kNow - 1, {}, true);
    REQUIRE(waitUntil([&] { return f.titles().contains(QStringLiteral("brand new")); }));
    CHECK_FALSE(f.titles().contains(QStringLiteral("very old")));

    REQUIRE(f.model.canFetchMore({}));
    f.model.fetchMore({});
    REQUIRE(waitUntil([&] { return f.titles().contains(QStringLiteral("very old")); }));
    CHECK(f.titles().size() == Model::kPageSize + 7);
    CHECK(f.titles().last() == QStringLiteral("very old"));
}

TEST_CASE("removed and hidden articles leave with their empty headings", "[article_model]") {
    Fixture f;
    const qint64 feed = addFeed(f.storage, QStringLiteral("News"));
    const qint64 today = f.add(feed, QStringLiteral("today"), kNow - 10);
    const qint64 alsoToday = f.add(feed, QStringLiteral("also today"), kNow - 20);
    const qint64 yesterday = f.add(feed, QStringLiteral("yesterday"), at(2026, 6, 14));
    f.add(feed, QStringLiteral("old"), at(2025, 1, 1));
    REQUIRE(f.load());

    f.actions.setHidden({yesterday}, true);
    REQUIRE(waitUntil([&] { return f.model.rowOf(yesterday) < 0; }));
    CHECK(f.rows() == QStringList{"# Today", "today", "also today", "# 2025", "old"});

    f.remove(today);
    REQUIRE(waitUntil([&] { return f.model.rowOf(today) < 0; }));
    CHECK(f.rows() == QStringList{"# Today", "also today", "# 2025", "old"});
    CHECK(f.model.rowOf(alsoToday) == 1);

    f.actions.undo();  // The hidden one returns to its place.
    REQUIRE(waitUntil([&] { return f.model.rowOf(yesterday) >= 0; }));
    CHECK(f.rows()
          == QStringList{"# Today", "also today", "# Yesterday", "yesterday", "# 2025", "old"});
}

TEST_CASE("an article whose date changes moves under the right heading", "[article_model]") {
    Fixture f;
    const qint64 feed = addFeed(f.storage, QStringLiteral("News"));
    const qint64 a = f.add(feed, QStringLiteral("a"), kNow - 10);
    f.add(feed, QStringLiteral("b"), kNow - 20);
    REQUIRE(f.load());
    f.redate(a, at(2026, 6, 14));
    CHECK(waitUntil([&] {
        return f.rows() == QStringList{"# Today", "b", "# Yesterday", "a"};
    }));
    CHECK(f.model.data(f.model.index(f.model.rowOf(a)), Model::PublishedAtRole).toLongLong()
          == at(2026, 6, 14));
}

TEST_CASE("a preview picture's address follows the page", "[article_model]") {
    Fixture f;
    const qint64 feed = addFeed(f.storage, QStringLiteral("News"));
    test::ArticleSeed seed;
    seed.title = QStringLiteral("picture");
    seed.publishedAt = kNow - 10;
    seed.html = QStringLiteral("<p>x</p><img src=\"https://img.example/a.png\">");
    const qint64 id = addArticle(f.storage, feed, seed);
    REQUIRE(f.load());
    CHECK(waitUntil([&] {
        return f.model.data(f.model.index(f.model.rowOf(id)), Model::ImageUrlRole).toString()
            == QStringLiteral("https://img.example/a.png");
    }));
}

TEST_CASE("dragged rows carry article ids and titles, headings carry nothing",
          "[article_model]") {
    Fixture f;
    const qint64 feed = addFeed(f.storage, QStringLiteral("News"));
    const qint64 a = f.add(feed, QStringLiteral("a"), kNow - 10);
    const qint64 b = f.add(feed, QStringLiteral("b"), kNow - 20);
    REQUIRE(f.load());
    const std::unique_ptr<QMimeData> data(
        f.model.mimeData({f.model.index(0), f.model.index(1), f.model.index(2)}));
    CHECK(data->data(Model::mimeType())
          == QByteArray::number(a) + ',' + QByteArray::number(b));
    CHECK(data->text() == QStringLiteral("a\nb"));
    CHECK(f.model.mimeTypes() == QStringList{Model::mimeType()});
}

// ---- Duplicates

namespace {

// Three feeds carry the same story; `first` published it first.
struct Story : Fixture {
    qint64 feedA = addFeed(storage, QStringLiteral("A"));
    qint64 feedB = addFeed(storage, QStringLiteral("B"));
    qint64 feedC = addFeed(storage, QStringLiteral("C"));
    qint64 first = add(feedA, QStringLiteral("story at A"), kNow - 3000, QStringLiteral("story"));
    qint64 second = add(feedB, QStringLiteral("story at B"), kNow - 2000, QStringLiteral("story"));
    qint64 third = add(feedC, QStringLiteral("story at C"), kNow - 1000, QStringLiteral("story"));
    qint64 other = add(feedC, QStringLiteral("other"), kNow - 1500);

    static ui::ListQuery collapsed() {
        ui::ListQuery query;
        query.collapseDuplicates = true;
        return query;
    }
};

}  // namespace

TEST_CASE("copies of a story collapse into its first publication and expand again",
          "[article_model]") {
    Story f;
    REQUIRE(f.load(Story::collapsed()));
    CHECK(f.rows() == QStringList{"# Today", "other", "story at A"});
    CHECK(f.countOf(f.first) == 2);
    CHECK(f.countOf(f.other) == 0);

    QSignalSpy changed(&f.model, &QAbstractItemModel::dataChanged);
    f.model.toggleDuplicates(f.first);
    REQUIRE(waitUntil([&] { return f.model.rowCount() == 5; }));
    CHECK(f.rows() == QStringList{"# Today", "other", "story at A", "+ C", "+ B"});
    const ui::ArticleRow* primary = f.model.articleAt(f.model.rowOf(f.first));
    CHECK(primary->isExpanded);
    CHECK(f.model.articleAt(3)->isDuplicate);
    CHECK(f.model.nextArticle(2, 1) == 3);  // Copies can be walked to.
    CHECK_FALSE(changed.isEmpty());

    f.model.toggleDuplicates(f.third);  // A copy has nothing to expand.
    f.model.toggleDuplicates(f.other);  // Neither has a single article.
    settle(f.storage);
    CHECK(f.model.rowCount() == 5);

    f.model.toggleDuplicates(f.first);
    CHECK(f.rows() == QStringList{"# Today", "other", "story at A"});
    CHECK_FALSE(f.model.articleAt(f.model.rowOf(f.first))->isExpanded);
    CHECK(f.countOf(f.first) == 2);
}

TEST_CASE("expanding twice before the copies arrive lists them once", "[article_model]") {
    Story f;
    REQUIRE(f.load(Story::collapsed()));
    f.model.toggleDuplicates(f.first);
    f.model.toggleDuplicates(f.first);
    settle(f.storage);
    CHECK(f.rows() == QStringList{"# Today", "other", "story at A", "+ C", "+ B"});
}

TEST_CASE("duplicates group only across feeds, within the window, when asked", "[article_model]") {
    Story f;
    ui::ListQuery plain;
    REQUIRE(f.load(plain));
    CHECK(f.titles().size() == 4);

    ui::ListQuery oneFeed = Story::collapsed();
    oneFeed.scope = Scope::feed(f.feedB);
    REQUIRE(f.load(oneFeed));
    CHECK(f.titles() == QStringList{"story at B"});
    CHECK(f.countOf(f.second) == 0);

    // A week later is a different story.
    f.add(f.feedB, QStringLiteral("rerun"), kNow - 8 * 86400, QStringLiteral("old news"));
    f.add(f.feedA, QStringLiteral("original"), kNow - 20 * 86400, QStringLiteral("old news"));
    REQUIRE(f.load(Story::collapsed()));
    CHECK(f.titles() == QStringList{"other", "story at A", "rerun", "original"});
}

TEST_CASE("a later copy raises the count without moving the row", "[article_model]") {
    Story f;
    f.remove(f.third);
    REQUIRE(f.load(Story::collapsed()));
    REQUIRE(f.countOf(f.first) == 1);
    const qint64 feedD = addFeed(f.storage, QStringLiteral("D"));
    f.add(feedD, QStringLiteral("story at D"), kNow - 500, QStringLiteral("story"), true);
    REQUIRE(waitUntil([&] { return f.countOf(f.first) == 2; }));
    CHECK(f.titles() == QStringList{"other", "story at A"});

    // Even an older copy leaves the row the reader can already see.
    const qint64 feedE = addFeed(f.storage, QStringLiteral("E"));
    f.add(feedE, QStringLiteral("story at E"), kNow - 4000, QStringLiteral("story"), true);
    REQUIRE(waitUntil([&] { return f.countOf(f.first) == 3; }));
    CHECK(f.titles() == QStringList{"other", "story at A"});
}

TEST_CASE("when the shown copy goes, the next one takes its place", "[article_model]") {
    Story f;
    REQUIRE(f.load(Story::collapsed()));
    f.model.toggleDuplicates(f.first);
    REQUIRE(waitUntil([&] { return f.model.rowCount() == 5; }));

    f.remove(f.first);
    REQUIRE(waitUntil([&] { return f.titles() == QStringList{"other", "story at B"}; }));
    CHECK(f.countOf(f.second) == 1);
    CHECK(f.model.rowOf(f.third) < 0);
}

TEST_CASE("an article read in the Unread view still expands", "[article_model]") {
    Story f;
    ui::ListQuery query = Story::collapsed();
    query.scope = Scope::unread();
    REQUIRE(f.load(query));
    REQUIRE(f.countOf(f.first) == 2);
    f.actions.markRead({f.first});
    REQUIRE(waitUntil([&] {
        return f.model.data(f.model.index(f.model.rowOf(f.first)), Model::IsReadRole).toBool();
    }));
    f.model.toggleDuplicates(f.first);
    CHECK(waitUntil([&] {
        return f.rows() == QStringList{"# Today", "other", "story at A", "+ C", "+ B"};
    }));
}
