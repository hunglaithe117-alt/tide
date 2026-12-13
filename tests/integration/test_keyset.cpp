// 08 §4 test 4 — keyset paging under concurrent writes (T1.5).
//
// "Concurrent" here means interleaved: rows are inserted between page fetches on the same
// connection, which is the write pattern that breaks an OFFSET-based pager. A keyset pager must
// return every row of the original snapshot exactly once and must not leak rows that were
// inserted above the cursor.
#include <catch2/catch_test_macros.hpp>

#include <QSet>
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

using tide::ArticleListItem;
using tide::ArticleQuery;
using tide::IngestDelta;
using tide::KeysetCursor;
using tide::Scope;
using tide::SortOrder;
using tide::storage::ArticleRepository;
using tide::storage::Database;
using tide::storage::FeedRepository;
using tide::storage::IngestArticle;
using tide::storage::IngestRequest;
using tide::storage::IngestTransaction;
using tide::storage::MigrationRunner;
using tide::storage::PageFilter;
using tide::storage::StorageError;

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

IngestArticle makeItem(const QString& guid, const QString& title, qint64 publishedAt,
                       const QString& body) {
    IngestArticle item;
    item.guid = guid;
    item.url = QStringLiteral("https://example.test/a/%1").arg(guid);
    item.title = title;
    item.contentText = body;
    item.summary = title;
    item.hash = tide::core::articleDuplicateHash(title, body);
    item.publishedAt = publishedAt;
    return item;
}

QVector<qint64> ingestBatch(Database& db, qint64 feedId, const QVector<IngestArticle>& items) {
    IngestRequest request;
    request.feedId = feedId;
    request.fetchedAt = kNow;
    request.items = items;
    IngestDelta delta;
    IngestTransaction ingest(db);
    const auto failure = ingest.ingest(request, &delta);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    REQUIRE(delta.insertedIds.size() == items.size());
    return delta.insertedIds;
}

QVector<ArticleListItem> fetchPage(Database& db, const ArticleQuery& query) {
    ArticleRepository articles(db);
    QVector<ArticleListItem> rows;
    const auto failure = articles.page(query, PageFilter{}, &rows);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    return rows;
}

int articleCount(Database& db) {
    ArticleRepository articles(db);
    QVector<ArticleListItem> rows;
    const auto failure = articles.page(ArticleQuery{}, PageFilter{}, &rows);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    return static_cast<int>(rows.size());
}

}  // namespace

TEST_CASE("test_keyset_date_pages_skip_and_duplicate_nothing_when_newer_rows_arrive", "[keyset]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feedId = addFeed(*db, QStringLiteral("k1"));

    QVector<IngestArticle> originals;
    originals.reserve(60);
    for (int index = 0; index < 60; ++index) {
        originals.append(makeItem(QStringLiteral("guid-%1").arg(index),
                                  QStringLiteral("Title %1").arg(index), kNow - index,
                                  QStringLiteral("body %1").arg(index)));
    }
    const QVector<qint64> originalIds = ingestBatch(*db, feedId, originals);
    REQUIRE(articleCount(*db) == 60);

    ArticleQuery query;
    query.limit = 20;
    const QVector<ArticleListItem> page1 = fetchPage(*db, query);
    REQUIRE(page1.size() == 20);

    // The write that breaks an OFFSET pager: twenty rows newer than everything on page 1.
    QVector<IngestArticle> interleaved;
    for (int index = 0; index < 20; ++index) {
        interleaved.append(makeItem(QStringLiteral("new-%1").arg(index),
                                    QStringLiteral("New %1").arg(index), kNow + 1000 + index,
                                    QStringLiteral("new body %1").arg(index)));
    }
    const QVector<qint64> interleavedIds = ingestBatch(*db, feedId, interleaved);
    REQUIRE(articleCount(*db) == 80);

    const KeysetCursor cursor1 = KeysetCursor::forDate(page1.constLast().publishedAt,
                                                      page1.constLast().id);
    query.cursor = cursor1;
    const QVector<ArticleListItem> page2 = fetchPage(*db, query);
    REQUIRE(page2.size() == 20);

    query.cursor = KeysetCursor::forDate(page2.constLast().publishedAt, page2.constLast().id);
    const QVector<ArticleListItem> page3 = fetchPage(*db, query);
    REQUIRE(page3.size() == 20);

    QVector<qint64> seen;
    seen.reserve(60);
    for (const QVector<ArticleListItem>& page : {page1, page2, page3}) {
        for (const ArticleListItem& row : page) {
            seen.append(row.id);
        }
    }

    const QSet<qint64> unique(seen.begin(), seen.end());
    CHECK(unique.size() == 60);
    CHECK(static_cast<int>(seen.size()) == 60);
    for (const qint64 id : originalIds) {
        CHECK(unique.contains(id));
    }
    for (const qint64 id : interleavedIds) {
        CHECK(!unique.contains(id));
    }
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_keyset_relevance_pages_cover_every_match_exactly_once", "[keyset]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feedId = addFeed(*db, QStringLiteral("k1"));

    // Distinct term frequencies give distinct bm25 scores, which is what a rank cursor needs.
    QVector<IngestArticle> items;
    items.reserve(40);
    for (int index = 0; index < 40; ++index) {
        const QString body =
                QStringLiteral("alpha ").repeated(index + 1) + QStringLiteral("filler");
        items.append(makeItem(QStringLiteral("guid-%1").arg(index),
                              QStringLiteral("Doc %1").arg(index), kNow - index, body));
    }
    const QVector<qint64> ids = ingestBatch(*db, feedId, items);
    REQUIRE(articleCount(*db) == 40);

    ArticleQuery query;
    query.scope = Scope::search(QStringLiteral("alpha"));
    query.sort = SortOrder::RelevanceAsc;
    query.limit = 10;

    QVector<qint64> seen;
    QVector<double> ranks;
    std::optional<KeysetCursor> cursor;
    for (int page = 0; page < 4; ++page) {
        query.cursor = cursor;
        const QVector<ArticleListItem> rows = fetchPage(*db, query);
        REQUIRE(rows.size() == 10);
        for (const ArticleListItem& row : rows) {
            seen.append(row.id);
            ranks.append(row.searchRank);
        }
        cursor = KeysetCursor::forRank(rows.constLast().searchRank, rows.constLast().id);
    }

    const QSet<qint64> unique(seen.begin(), seen.end());
    CHECK(unique.size() == 40);
    CHECK(static_cast<int>(seen.size()) == 40);
    for (const qint64 id : ids) {
        CHECK(unique.contains(id));
    }
    for (qsizetype index = 1; index < ranks.size(); ++index) {
        CHECK(ranks.at(index) > ranks.at(index - 1));
    }
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_keyset_pages_split_a_second_of_equal_timestamps_by_id", "[keyset]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feedId = addFeed(*db, QStringLiteral("k1"));

    // 08 §4 test 4's real hazard in miniature: every row shares one published_at, so only the id
    // tie-break keeps the pages from overlapping.
    QVector<IngestArticle> items;
    items.reserve(45);
    for (int index = 0; index < 45; ++index) {
        items.append(makeItem(QStringLiteral("guid-%1").arg(index),
                              QStringLiteral("Title %1").arg(index), kNow,
                              QStringLiteral("body %1").arg(index)));
    }
    const QVector<qint64> ids = ingestBatch(*db, feedId, items);

    ArticleQuery query;
    query.limit = 20;
    QVector<qint64> seen;
    std::optional<KeysetCursor> cursor;
    for (int page = 0; page < 3; ++page) {
        query.cursor = cursor;
        const QVector<ArticleListItem> rows = fetchPage(*db, query);
        REQUIRE(!rows.isEmpty());
        for (const ArticleListItem& row : rows) {
            seen.append(row.id);
            CHECK(row.publishedAt == kNow);
        }
        cursor = KeysetCursor::forDate(rows.constLast().publishedAt, rows.constLast().id);
    }

    const QSet<qint64> unique(seen.begin(), seen.end());
    CHECK(static_cast<int>(seen.size()) == 45);
    CHECK(unique.size() == 45);
    for (const qint64 id : ids) {
        CHECK(unique.contains(id));
    }
    CHECK(db->close() == std::nullopt);
}
