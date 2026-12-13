// 08 §4 test 2 — idempotent double ingest, plus the FTS assertions T1.5 correction 3 inverted.
//
// The tests drive the repositories directly on this thread: a repository is a value over the
// storage thread's single connection, and a test thread is exactly one thread. Everything that
// touches SQL goes through the repository API, so no test here names a sqlite3 type (T1.3
// correction 2).
#include <catch2/catch_test_macros.hpp>

#include <QSet>
#include <QTemporaryDir>
#include <QUrl>
#include <QVector>

#include <optional>

#include "core/hash.h"
#include "core/types.h"
#include "storage/database.h"
#include "storage/migration_runner.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/fetch_log_repository.h"
#include "storage/repositories/ingest.h"
#include "storage/repositories/query_builder.h"
#include "storage/repositories/transaction.h"

using tide::ArticleQuery;
using tide::ArticleListItem;
using tide::IngestDelta;
using tide::ParsedEnclosure;
using tide::Scope;
using tide::storage::ArticleRepository;
using tide::storage::Database;
using tide::storage::FeedRepository;
using tide::storage::IngestArticle;
using tide::storage::IngestRequest;
using tide::storage::IngestTransaction;
using tide::storage::MigrationRunner;
using tide::storage::StorageError;
using tide::storage::Transaction;

namespace {

constexpr qint64 kFetchedAt = 1700000000;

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
    feed.createdAt = kFetchedAt;
    feed.updatedAt = kFetchedAt;
    qint64 id = 0;
    const auto failure = feeds.insert(feed, &id);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    return id;
}

ParsedEnclosure makeEnclosure(const QString& name) {
    ParsedEnclosure enclosure;
    enclosure.url = QUrl(QStringLiteral("https://cdn.test/media/%1.mp3").arg(name));
    enclosure.mime = QStringLiteral("audio/mpeg");
    enclosure.byteLength = 2048;
    enclosure.title = QStringLiteral("Enclosure %1").arg(name);
    return enclosure;
}

IngestArticle makeItem(int index) {
    IngestArticle item;
    item.guid = QStringLiteral("guid-%1").arg(index);
    item.url = QStringLiteral("https://example.test/article/%1").arg(index);
    item.title = QStringLiteral("Title %1").arg(index);
    item.author = QStringLiteral("Author %1").arg(index);
    item.summary = QStringLiteral("Summary %1").arg(index);
    item.contentHtml = QStringLiteral("<p>Body %1</p>").arg(index);
    // One unique token per item keeps every search assertion unambiguous.
    item.contentText = QStringLiteral("body token%1 shared").arg(index);
    item.hash = tide::core::articleDuplicateHash(item.title, item.contentText);
    item.publishedAt = kFetchedAt - index;
    item.enclosures = {makeEnclosure(QStringLiteral("a%1").arg(index)),
                       makeEnclosure(QStringLiteral("b%1").arg(index))};
    return item;
}

IngestRequest makeRequest(qint64 feedId, int count) {
    IngestRequest request;
    request.feedId = feedId;
    request.fetchedAt = kFetchedAt;
    request.metadata.etag = QStringLiteral("\"etag-1\"");
    request.metadata.lastModified = QStringLiteral("Mon, 01 Jan 2024 00:00:00 GMT");
    request.metadata.title = QStringLiteral("Publisher Title");
    request.metadata.siteUrl = QStringLiteral("https://example.test/");
    request.metadata.nextFetchAt = kFetchedAt + 1800;
    request.fetchLog.startedAt = kFetchedAt - 1;
    request.fetchLog.finishedAt = kFetchedAt;
    request.fetchLog.httpStatus = 200;
    request.fetchLog.byteCount = 4096;
    request.items.reserve(count);
    for (int index = 0; index < count; ++index) {
        request.items.append(makeItem(index));
    }
    return request;
}

int countArticles(Database& db) {
    ArticleRepository articles(db);
    QVector<ArticleListItem> rows;
    const auto failure = articles.page(ArticleQuery{}, tide::storage::PageFilter{}, &rows);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    return static_cast<int>(rows.size());
}

QVector<ArticleListItem> search(Database& db, const QString& matchExpression) {
    ArticleRepository articles(db);
    ArticleQuery query;
    query.scope = Scope::search(matchExpression);
    query.sort = tide::SortOrder::RelevanceAsc;
    query.limit = tide::storage::kMaxPageLimit;
    QVector<ArticleListItem> rows;
    const auto failure = articles.page(query, tide::storage::PageFilter{}, &rows);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    return rows;
}

tide::ArticleDetail readDetail(Database& db, qint64 articleId) {
    ArticleRepository articles(db);
    tide::ArticleDetail article;
    bool found = false;
    const auto failure = articles.detail(articleId, &article, &found);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    REQUIRE(found);
    return article;
}

}  // namespace

TEST_CASE("test_ingest_same_feed_twice_keeps_one_row_per_guid", "[ingest]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feedId = addFeed(*db, QStringLiteral("k1"));

    // The user's rename must survive an ingest that rewrites the publisher title.
    {
        FeedRepository feeds(*db);
        tide::Feed feed;
        bool found = false;
        REQUIRE(feeds.get(feedId, &feed, &found) == std::nullopt);
        REQUIRE(found);
        feed.customTitle = QStringLiteral("My Name");
        REQUIRE(feeds.update(feed) == std::nullopt);
    }

    IngestTransaction ingest(*db);
    IngestRequest first = makeRequest(feedId, 100);
    IngestDelta firstDelta;
    REQUIRE(ingest.ingest(first, &firstDelta) == std::nullopt);
    CHECK(firstDelta.insertedIds.size() == 100);
    CHECK(firstDelta.updatedIds.isEmpty());
    CHECK(countArticles(*db) == 100);

    {
        FeedRepository feeds(*db);
        tide::Feed feed;
        bool found = false;
        REQUIRE(feeds.get(feedId, &feed, &found) == std::nullopt);
        REQUIRE(found);
        CHECK(feed.customTitle == QStringLiteral("My Name"));
        CHECK(feed.title == QStringLiteral("Publisher Title"));
        CHECK(feed.etag == QStringLiteral("\"etag-1\""));
        CHECK(feed.nextFetchAt == kFetchedAt + 1800);
        CHECK(feed.errorCount == 0);
        CHECK(feed.lastSuccessAt == kFetchedAt);
    }

    // 02 §5.4 step 5 — one diagnostics row per fetch.
    {
        tide::storage::FetchLogRepository logs(*db);
        QVector<tide::storage::FetchLogRow> rows;
        REQUIRE(logs.recent(feedId, 10, &rows) == std::nullopt);
        REQUIRE(rows.size() == 1);
        CHECK(rows.constFirst().httpStatus == 200);
        CHECK(rows.constFirst().itemCount == 100);
    }

    IngestRequest second = makeRequest(feedId, 100);
    second.fetchedAt = kFetchedAt + 60;
    IngestDelta secondDelta;
    REQUIRE(ingest.ingest(second, &secondDelta) == std::nullopt);

    // 08 §4 test 2 — a re-ingest is a no-op: no new rows, no updated rows, and therefore no
    // FTS5 trigger work on any article.
    CHECK(secondDelta.insertedIds.isEmpty());
    CHECK(secondDelta.updatedIds.isEmpty());
    CHECK(countArticles(*db) == 100);

    // The enclosures did not double either (D-009.1).
    const tide::ArticleDetail article = readDetail(*db, firstDelta.insertedIds.value(0));
    CHECK(article.enclosures.size() == 2);
    CHECK(db->integrityCheck() == std::nullopt);

    // A re-ingest is still a fetch, so it logs its own row even though it changed no article.
    {
        tide::storage::FetchLogRepository logs(*db);
        QVector<tide::storage::FetchLogRow> rows;
        REQUIRE(logs.recent(feedId, 10, &rows) == std::nullopt);
        CHECK(rows.size() == 2);
    }
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_ingest_replaces_the_enclosure_set_without_duplicates", "[ingest]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feedId = addFeed(*db, QStringLiteral("k1"));

    IngestTransaction ingest(*db);
    IngestRequest first = makeRequest(feedId, 1);
    first.items[0].enclosures = {makeEnclosure(QStringLiteral("a")),
                                 makeEnclosure(QStringLiteral("b"))};
    IngestDelta delta;
    REQUIRE(ingest.ingest(first, &delta) == std::nullopt);
    const qint64 articleId = delta.insertedIds.value(0);
    REQUIRE(readDetail(*db, articleId).enclosures.size() == 2);

    // The feed dropped "a" and added "c": the stored set must be exactly {b, c}.
    IngestRequest second = makeRequest(feedId, 1);
    second.items[0].enclosures = {makeEnclosure(QStringLiteral("b")),
                                  makeEnclosure(QStringLiteral("c"))};
    REQUIRE(ingest.ingest(second, &delta) == std::nullopt);
    QSet<QString> urls;
    for (const tide::Enclosure& enclosure : readDetail(*db, articleId).enclosures) {
        urls.insert(enclosure.url);
    }
    CHECK(urls == QSet<QString>{QStringLiteral("https://cdn.test/media/b.mp3"),
                                QStringLiteral("https://cdn.test/media/c.mp3")});

    // Repeating the same fetch is idempotent, not additive.
    IngestRequest third = makeRequest(feedId, 1);
    third.items[0].enclosures = {makeEnclosure(QStringLiteral("b")),
                                 makeEnclosure(QStringLiteral("c"))};
    REQUIRE(ingest.ingest(third, &delta) == std::nullopt);
    CHECK(readDetail(*db, articleId).enclosures.size() == 2);
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_ingest_changed_title_updates_one_row_and_keeps_read_state", "[ingest]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feedId = addFeed(*db, QStringLiteral("k1"));

    IngestTransaction ingest(*db);
    IngestRequest first = makeRequest(feedId, 10);
    IngestDelta firstDelta;
    REQUIRE(ingest.ingest(first, &firstDelta) == std::nullopt);
    REQUIRE(firstDelta.insertedIds.size() == 10);
    const qint64 articleId = firstDelta.insertedIds.at(3);

    ArticleRepository articles(*db);
    REQUIRE(articles.setRead(articleId, true, kFetchedAt - 5) == std::nullopt);

    IngestRequest second = makeRequest(feedId, 10);
    second.fetchedAt = kFetchedAt + 60;
    second.items[3].title = QStringLiteral("A corrected title");
    IngestDelta secondDelta;
    REQUIRE(ingest.ingest(second, &secondDelta) == std::nullopt);

    CHECK(secondDelta.insertedIds.isEmpty());
    REQUIRE(secondDelta.updatedIds.size() == 1);
    CHECK(secondDelta.updatedIds.value(0) == articleId);

    const tide::ArticleDetail article = readDetail(*db, articleId);
    CHECK(article.title == QStringLiteral("A corrected title"));
    // A refresh rewrites what the publisher owns and nothing the reader does.
    CHECK(article.isRead);
    CHECK(article.readAt == kFetchedAt - 5);
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_ingest_second_fetch_in_the_same_second_classifies_only_the_new_guid", "[ingest]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feedId = addFeed(*db, QStringLiteral("k1"));

    IngestTransaction ingest(*db);
    IngestRequest first = makeRequest(feedId, 5);
    IngestDelta firstDelta;
    REQUIRE(ingest.ingest(first, &firstDelta) == std::nullopt);

    // Same fetched_at: the pre-query, not a timestamp comparison, is what decides "inserted".
    IngestRequest second = makeRequest(feedId, 6);
    IngestDelta secondDelta;
    REQUIRE(ingest.ingest(second, &secondDelta) == std::nullopt);

    REQUIRE(secondDelta.insertedIds.size() == 1);
    CHECK(secondDelta.updatedIds.isEmpty());
    CHECK(countArticles(*db) == 6);
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_ingest_title_and_note_edits_reindex_while_mark_read_does_not", "[ingest]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feedId = addFeed(*db, QStringLiteral("k1"));

    IngestTransaction ingest(*db);
    IngestRequest first = makeRequest(feedId, 1);
    first.items[0].title = QStringLiteral("Alpha Widgets");
    IngestDelta delta;
    REQUIRE(ingest.ingest(first, &delta) == std::nullopt);
    const qint64 articleId = delta.insertedIds.value(0);

    REQUIRE(search(*db, QStringLiteral("Alpha")).size() == 1);
    const double rankBefore = search(*db, QStringLiteral("Alpha")).value(0).searchRank;

    // T1.5 correction 3 — a mark-read must not touch the index, so the rank is bit-identical.
    ArticleRepository articles(*db);
    REQUIRE(articles.setRead(articleId, true, kFetchedAt) == std::nullopt);
    const QVector<ArticleListItem> afterRead = search(*db, QStringLiteral("Alpha"));
    REQUIRE(afterRead.size() == 1);
    CHECK(afterRead.value(0).searchRank == rankBefore);

    // An ingest that changes only the title goes through the value-guarded trigger, so the new
    // text is findable and the old text is gone.
    IngestRequest second = makeRequest(feedId, 1);
    second.fetchedAt = kFetchedAt + 60;
    second.items[0].title = QStringLiteral("Beta Gadgets");
    REQUIRE(ingest.ingest(second, &delta) == std::nullopt);
    CHECK(search(*db, QStringLiteral("Alpha")).isEmpty());
    CHECK(search(*db, QStringLiteral("Beta")).size() == 1);

    // The note is indexed too, and setNote is not an ingest path.
    REQUIRE(articles.setNote(articleId, QStringLiteral("zebra crossing")) == std::nullopt);
    CHECK(search(*db, QStringLiteral("zebra")).size() == 1);
    CHECK(search(*db, QStringLiteral("Alpha")).isEmpty());
    CHECK(db->integrityCheck() == std::nullopt);
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_ingest_delete_leaves_the_fts_index_consistent", "[ingest]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feedId = addFeed(*db, QStringLiteral("k1"));

    IngestTransaction ingest(*db);
    IngestRequest request = makeRequest(feedId, 3);
    IngestDelta delta;
    REQUIRE(ingest.ingest(request, &delta) == std::nullopt);
    REQUIRE(search(*db, QStringLiteral("token1")).size() == 1);

    ArticleRepository articles(*db);
    REQUIRE(articles.remove(delta.insertedIds.value(1)) == std::nullopt);

    // The external-content delete trigger ran, so the index and the content table still agree.
    CHECK(db->integrityCheck() == std::nullopt);
    CHECK(search(*db, QStringLiteral("token1")).isEmpty());
    CHECK(search(*db, QStringLiteral("token0")).size() == 1);
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_ingest_missing_published_at_is_stored_at_the_fetch_time", "[ingest]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feedId = addFeed(*db, QStringLiteral("k1"));

    IngestTransaction ingest(*db);
    IngestRequest request = makeRequest(feedId, 1);
    request.items[0].publishedAt = 0;
    IngestDelta delta;
    REQUIRE(ingest.ingest(request, &delta) == std::nullopt);
    REQUIRE(delta.insertedIds.size() == 1);

    const qint64 articleId = delta.insertedIds.value(0);
    const tide::ArticleDetail article = readDetail(*db, articleId);
    // An item with no published date is not stamped with the epoch: it takes the fetch time.
    CHECK(article.publishedAt == kFetchedAt);
    CHECK(article.fetchedAt == kFetchedAt);

    // A second article published one minute before the fetch sorts below it, which only holds
    // when the first article's key moved off 1970.
    IngestRequest older = makeRequest(feedId, 1);
    older.items[0].guid = QStringLiteral("guid-older");
    older.items[0].publishedAt = kFetchedAt - 60;
    IngestDelta olderDelta;
    REQUIRE(ingest.ingest(older, &olderDelta) == std::nullopt);

    ArticleRepository articles(*db);
    ArticleQuery query;
    query.scope = Scope::feed(feedId);
    query.limit = tide::storage::kMaxPageLimit;
    QVector<ArticleListItem> rows;
    REQUIRE(articles.page(query, tide::storage::PageFilter{}, &rows) == std::nullopt);
    REQUIRE(rows.size() == 2);
    CHECK(rows.at(0).id == articleId);
    CHECK(rows.at(0).publishedAt == kFetchedAt);
    CHECK(rows.at(1).publishedAt == kFetchedAt - 60);
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_ingest_duplicate_guid_inside_one_batch_is_classified_once", "[ingest]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    const qint64 feedId = addFeed(*db, QStringLiteral("k1"));

    IngestRequest request = makeRequest(feedId, 0);
    IngestArticle first = makeItem(0);
    IngestArticle last = makeItem(1);
    last.guid = first.guid;
    request.items = {first, last};

    IngestTransaction ingest(*db);
    IngestDelta delta;
    REQUIRE(ingest.ingest(request, &delta) == std::nullopt);

    // One guid, one row, one classification: the later occurrence is what the upsert commits,
    // so the same id must never be reported as both inserted and updated.
    CHECK(delta.insertedIds.size() == 1);
    CHECK(delta.updatedIds.isEmpty());
    CHECK(delta.insertedIds.size() + delta.updatedIds.size() == 1);
    CHECK(countArticles(*db) == 1);
    CHECK(readDetail(*db, delta.insertedIds.value(0)).title == last.title);
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_ingest_failed_inner_transaction_leaves_the_outer_transaction_open", "[ingest]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());

    Transaction outer(*db, "test outer");
    REQUIRE(outer.failure() == std::nullopt);

    tide::Feed feed;
    feed.url = QStringLiteral("https://example.test/outer");
    feed.urlKey = QStringLiteral("outer");
    feed.title = QStringLiteral("Outer");
    feed.createdAt = kFetchedAt;
    feed.updatedAt = kFetchedAt;
    qint64 feedId = 0;
    REQUIRE(FeedRepository(*db).insert(feed, &feedId) == std::nullopt);

    {
        // BEGIN IMMEDIATE cannot nest. This object opened nothing, so its destructor must not
        // roll back the transaction that was already open.
        Transaction inner(*db, "test inner");
        REQUIRE(inner.failure().has_value());
    }

    REQUIRE(outer.commit() == std::nullopt);
    tide::Feed stored;
    bool found = false;
    REQUIRE(FeedRepository(*db).get(feedId, &stored, &found) == std::nullopt);
    CHECK(found);
    CHECK(db->close() == std::nullopt);
}
