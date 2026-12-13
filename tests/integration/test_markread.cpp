// 02 §5.5 — atomic mark-read returning the ids it changed, and the chunked undo (T1.5).
//
// The property under test is that the returned id set is exactly the set of rows the statement
// changed, so an undo of that set is a complete and correct reversal: nothing the user marked is
// left read, and nothing marked afterwards is unread.
#include <catch2/catch_test_macros.hpp>

#include <QSet>

#include <array>
#include <QTemporaryDir>
#include <QVector>

#include <optional>

#include "core/hash.h"
#include "core/types.h"
#include "storage/database.h"
#include "storage/migration_runner.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/ingest.h"
#include "storage/repositories/unread_count_cache.h"
#include "storage/repositories/query_builder.h"

using tide::ArticleDetail;
using tide::ArticleListItem;
using tide::ArticleQuery;
using tide::IngestDelta;
using tide::Scope;
using tide::storage::ArticleRepository;
using tide::storage::Database;
using tide::storage::FeedRepository;
using tide::storage::IngestArticle;
using tide::storage::IngestRequest;
using tide::storage::IngestTransaction;
using tide::storage::MigrationRunner;
using tide::storage::PageFilter;
using tide::storage::StorageError;
using tide::storage::UndoReport;

namespace {

constexpr qint64 kNow = 1700000000;

std::string detail(const std::optional<StorageError>& error) {
    return error.has_value() ? error->message.toStdString() : std::string{"<no error>"};
}

std::optional<Database> openMigrated(const QTemporaryDir& dir) {
    StorageError error;
    auto db = Database::open(dir.filePath(QStringLiteral("tide.db")), &error);
    if (!db.has_value()) {
        INFO(error.message.toStdString());
        return std::nullopt;
    }
    if (const auto migrated = MigrationRunner(tide::storage::defaultMigrations()).run(*db)) {
        INFO(migrated->message.toStdString());
        return std::nullopt;
    }
    return db;
}

qint64 addFeed(Database& db, const QString& urlKey) {
    FeedRepository feeds(db);
    tide::Feed feed;
    feed.url = QStringLiteral("https://example.test/") + urlKey;
    feed.urlKey = urlKey;
    feed.title = QStringLiteral("Feed %1").arg(urlKey);
    feed.createdAt = kNow;
    feed.updatedAt = kNow;
    qint64 id = 0;
    const auto failure = feeds.insert(feed, &id);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    return id;
}

QVector<qint64> ingest(Database& db, qint64 feedId, const QString& prefix, int count) {
    IngestRequest request;
    request.feedId = feedId;
    request.fetchedAt = kNow;
    request.items.reserve(count);
    for (int index = 0; index < count; ++index) {
        IngestArticle item;
        item.guid = QStringLiteral("%1-%2").arg(prefix).arg(index);
        item.url = QStringLiteral("https://example.test/%1/%2").arg(prefix).arg(index);
        item.title = QStringLiteral("%1 %2").arg(prefix).arg(index);
        item.contentText = QStringLiteral("body %1 %2").arg(prefix).arg(index);
        item.hash = tide::core::articleDuplicateHash(item.title, item.contentText);
        item.publishedAt = kNow - index;
        request.items.append(item);
    }
    IngestDelta delta;
    IngestTransaction transaction(db);
    const auto failure = transaction.ingest(request, &delta);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    REQUIRE(delta.insertedIds.size() == count);
    return delta.insertedIds;
}

ArticleDetail readDetail(Database& db, qint64 articleId) {
    ArticleRepository articles(db);
    ArticleDetail article;
    bool found = false;
    const auto failure = articles.detail(articleId, &article, &found);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    REQUIRE(found);
    return article;
}

QVector<ArticleListItem> page(Database& db, const Scope& scope, int limit) {
    ArticleRepository articles(db);
    ArticleQuery query;
    query.scope = scope;
    query.limit = limit;
    QVector<ArticleListItem> rows;
    const auto failure = articles.page(query, PageFilter{}, &rows);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    return rows;
}

}  // namespace

TEST_CASE("test_markread_scope_returns_exactly_the_rows_it_changed", "[markread]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feed1 = addFeed(*db, QStringLiteral("k1"));
    const qint64 feed2 = addFeed(*db, QStringLiteral("k2"));
    const QVector<qint64> feed1Ids = ingest(*db, feed1, QStringLiteral("one"), 10);
    ingest(*db, feed2, QStringLiteral("two"), 10);

    ArticleRepository articles(*db);
    QVector<qint64> marked;
    REQUIRE(articles.markRead(Scope::feed(feed1), PageFilter{}, kNow + 5, &marked) == std::nullopt);

    const QSet<qint64> markedSet(marked.begin(), marked.end());
    CHECK(marked.size() == 10);
    for (const qint64 id : feed1Ids) {
        CHECK(markedSet.contains(id));
    }
    for (const qint64 id : feed1Ids) {
        const ArticleDetail article = readDetail(*db, id);
        CHECK(article.isRead);
        CHECK(article.readAt == kNow + 5);
    }
    // The other feed is a different view and must not have been touched.
    for (const ArticleListItem& row : page(*db, Scope::feed(feed2), 200)) {
        CHECK(!row.isRead);
    }

    // A second mark-read of the same view changes nothing, so it returns nothing.
    QVector<qint64> again;
    REQUIRE(articles.markRead(Scope::feed(feed1), PageFilter{}, kNow + 6, &again) == std::nullopt);
    CHECK(again.isEmpty());
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_markread_undo_restores_exactly_the_returned_ids", "[markread]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feedId = addFeed(*db, QStringLiteral("k1"));
    ingest(*db, feedId, QStringLiteral("one"), 5);

    ArticleRepository articles(*db);
    QVector<qint64> marked;
    REQUIRE(articles.markRead(Scope::all(), PageFilter{}, kNow + 5, &marked) == std::nullopt);
    REQUIRE(marked.size() == 5);

    // Ingested after the mark-read, and then read by the user: the undo must leave it read
    // because it was never in the returned set.
    const QVector<qint64> laterIds = ingest(*db, feedId, QStringLiteral("later"), 1);
    const qint64 laterId = laterIds.value(0);
    REQUIRE(articles.setRead(laterId, true, kNow + 10) == std::nullopt);

    UndoReport report;
    REQUIRE(articles.undoMarkRead(marked, &report) == std::nullopt);
    CHECK(report.restored == 5);
    CHECK(report.chunkSizes == QVector<int>{5});

    for (const qint64 id : marked) {
        const ArticleDetail article = readDetail(*db, id);
        CHECK(!article.isRead);
        CHECK(article.readAt == 0);
    }
    const ArticleDetail later = readDetail(*db, laterId);
    CHECK(later.isRead);
    CHECK(later.readAt == kNow + 10);
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_markread_undo_of_1200_ids_runs_three_chunks_of_at_most_500", "[markread]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feedId = addFeed(*db, QStringLiteral("k1"));
    ingest(*db, feedId, QStringLiteral("bulk"), 1200);

    ArticleRepository articles(*db);
    QVector<qint64> marked;
    REQUIRE(articles.markRead(Scope::all(), PageFilter{}, kNow + 5, &marked) == std::nullopt);
    REQUIRE(marked.size() == 1200);

    QHash<qint64, int> unread;
    REQUIRE(articles.unreadCounts(&unread) == std::nullopt);
    CHECK(unread.value(feedId, 0) == 0);

    UndoReport report;
    REQUIRE(articles.undoMarkRead(marked, &report) == std::nullopt);
    CHECK(report.restored == 1200);
    // 02 §5.5 — blocks of 500, so 500 + 500 + 200 and never one unbounded IN list.
    CHECK(report.chunkSizes == QVector<int>{tide::storage::kUndoChunkSize,
                                            tide::storage::kUndoChunkSize,
                                            1200 - 2 * tide::storage::kUndoChunkSize});

    REQUIRE(articles.unreadCounts(&unread) == std::nullopt);
    CHECK(unread.value(feedId, 0) == 1200);
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_page_queries_never_return_a_hidden_article", "[markread]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feedId = addFeed(*db, QStringLiteral("k1"));
    const QVector<qint64> ids = ingest(*db, feedId, QStringLiteral("one"), 6);

    ArticleRepository articles(*db);
    const qint64 hiddenId = ids.value(0);
    REQUIRE(articles.setHidden(hiddenId, true) == std::nullopt);
    REQUIRE(articles.setStarred(hiddenId, true) == std::nullopt);

    // Every page predicate carries is_hidden = 0, and the partial indexes encode it, so a hidden
    // row cannot arrive through any scope (08 §1 verification (f)).
    const std::array<Scope, 4> scopes{Scope::all(), Scope::unread(), Scope::starred(),
                                      Scope::feed(feedId)};
    for (const Scope& scope : scopes) {
        for (const ArticleListItem& row : page(*db, scope, 200)) {
            CHECK(row.id != hiddenId);
        }
    }
    CHECK(page(*db, Scope::all(), 200).size() == 5);
    CHECK(page(*db, Scope::feed(feedId), 200).size() == 5);

    // Mark-all-read skips it too, so undo cannot resurrect a row the user cannot see.
    QVector<qint64> marked;
    REQUIRE(articles.markRead(Scope::all(), PageFilter{}, kNow + 5, &marked) == std::nullopt);
    CHECK(!marked.contains(hiddenId));
    CHECK(marked.size() == 5);
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_unread_count_cache_applies_read_deltas_without_going_negative", "[markread]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feed1 = addFeed(*db, QStringLiteral("k1"));
    const qint64 feed2 = addFeed(*db, QStringLiteral("k2"));
    ingest(*db, feed1, QStringLiteral("one"), 3);
    ingest(*db, feed2, QStringLiteral("two"), 2);

    // 02 §5.2 — the grouped query is the snapshot; the cache is what the sidebar then patches.
    tide::storage::UnreadCountCache cache;
    QHash<qint64, int> snapshot;
    ArticleRepository articles(*db);
    REQUIRE(articles.unreadCounts(&snapshot) == std::nullopt);
    cache.reset(snapshot);
    CHECK(cache.count(feed1) == 3);
    CHECK(cache.count(feed2) == 2);
    CHECK(cache.total() == 5);

    // Marking feed 1 read is one delta per feed, not a requery.
    QVector<qint64> marked;
    REQUIRE(articles.markRead(Scope::feed(feed1), PageFilter{}, kNow + 5, &marked) == std::nullopt);
    CHECK(marked.size() == 3);
    cache.add(feed1, -static_cast<int>(marked.size()));
    CHECK(cache.count(feed1) == 0);
    CHECK(cache.total() == 2);

    cache.add(feed1, -1);
    CHECK(cache.count(feed1) == 0);
    CHECK(db->close() == std::nullopt);
}
