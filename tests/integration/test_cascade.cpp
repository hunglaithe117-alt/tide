// Deleting a feed: rows cascade to articles, enclosures and article tags (which needs
// foreign_keys = ON), the FTS5 delete trigger fires, and a repeat delete is a no-op.
#include <catch2/catch_test_macros.hpp>

#include <QTemporaryDir>
#include <QUrl>
#include <QVector>

#include <optional>
#include <stdexcept>
#include <string>

#include "core/hash.h"
#include "core/types.h"
#include "storage/database.h"
#include "storage/migration_runner.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/tag_repository.h"
#include "storage/storage_engine.h"
#include "storage/storage_priority.h"

using tide::ArticleDetail;
using tide::ArticleListItem;
using tide::ArticleQuery;
using tide::Folder;
using tide::Scope;
using tide::storage::ArticleRepository;
using tide::storage::Database;
using tide::storage::FeedRepository;
using tide::storage::FolderRepository;
using tide::storage::IngestArticle;
using tide::storage::MigrationRunner;
using tide::storage::PageFilter;
using tide::storage::StorageContext;
using tide::storage::StorageEngine;
using tide::storage::StorageError;
using tide::storage::StoragePriority;
using tide::storage::TagRepository;
using tide::storage::UpsertOutcome;

namespace {

constexpr qint64 kNow = 1700000000;
constexpr int kMaxPage = tide::storage::kMaxPageLimit;
constexpr int kArticleCount = 3;

std::string detail(const std::optional<StorageError>& error) {
    return error.has_value() ? error->message.toStdString() : std::string{"<no error>"};
}

std::string startDetail(const std::optional<StorageError>& error) {
    return error.has_value() ? error->message.toStdString() : std::string{"<started>"};
}

// The engine opens an already-migrated file, as in every other engine test: migrations run on
// the caller's thread before the storage thread exists.
QString migratedDatabase(const QTemporaryDir& dir) {
    const QString path = dir.filePath(QStringLiteral("tide.db"));
    StorageError error;
    auto db = Database::open(path, &error);
    INFO(error.message.toStdString());
    REQUIRE(db.has_value());
    const auto migrated = MigrationRunner(tide::storage::defaultMigrations()).run(*db);
    INFO(detail(migrated));
    REQUIRE(migrated == std::nullopt);
    REQUIRE(db->close() == std::nullopt);
    return path;
}

// A storage-thread helper cannot assert (Catch2 assertions are not thread safe); it throws and
// the command's future carries the failure back.
[[noreturn]] void fail(const StorageError& error) {
    throw std::runtime_error(error.message.toStdString());
}

void requireNoError(const std::optional<StorageError>& error) {
    if (error.has_value()) {
        fail(error.value());
    }
}

QString tokenFor(int index) {
    return QStringLiteral("cascadetoken%1").arg(index);
}

struct Seed {
    qint64 folderId = 0;
    qint64 feedId = 0;
    qint64 tagId = 0;
    QVector<qint64> articleIds;
};

struct AttachProbe {
    bool missingArticleErrored = false;
    int attachedRows = 0;
};

qint64 insertFolder(StorageContext& context, const QString& name) {
    Folder folder;
    folder.name = name;
    folder.createdAt = kNow;
    qint64 folderId = 0;
    requireNoError(FolderRepository(context.db).insert(folder, &folderId));
    return folderId;
}

qint64 insertFeed(StorageContext& context, const QString& key, std::optional<qint64> folderId) {
    tide::Feed feed;
    feed.url = QStringLiteral("https://example.test/") + key;
    feed.urlKey = key;
    feed.title = QStringLiteral("Feed %1").arg(key);
    feed.folderId = folderId;
    feed.createdAt = kNow;
    feed.updatedAt = kNow;
    qint64 feedId = 0;
    requireNoError(FeedRepository(context.db).insert(feed, &feedId));
    return feedId;
}

qint64 insertArticle(StorageContext& context, qint64 feedId, int index) {
    IngestArticle item;
    item.guid = QStringLiteral("cascade-guid-%1").arg(index);
    item.url = QStringLiteral("https://example.test/cascade/%1").arg(index);
    item.title = QStringLiteral("Cascade %1").arg(index);
    item.contentText = tokenFor(index) + QStringLiteral(" body");
    item.hash = tide::core::articleDuplicateHash(item.title, item.contentText);
    item.publishedAt = kNow - index;

    ArticleRepository articles(context.db);
    UpsertOutcome outcome;
    requireNoError(articles.upsert(feedId, item, kNow, 0, &outcome));

    tide::ParsedEnclosure enclosure;
    enclosure.url = QUrl(QStringLiteral("https://cdn.test/cascade/%1.mp3").arg(index));
    enclosure.mime = QStringLiteral("audio/mpeg");
    enclosure.byteLength = 4096;
    enclosure.title = QStringLiteral("Enclosure %1").arg(index);
    requireNoError(articles.replaceEnclosures(outcome.id, {enclosure}));
    return outcome.id;
}

Seed seedFolderFeed(StorageEngine& engine) {
    auto future = engine.submit(StoragePriority::Interactive, [](StorageContext& context) {
        Seed seed;
        seed.folderId = insertFolder(context, QStringLiteral("Cascade"));
        seed.feedId = insertFeed(context, QStringLiteral("cascade"), seed.folderId);
        for (int index = 0; index < kArticleCount; ++index) {
            seed.articleIds.append(insertArticle(context, seed.feedId, index));
        }
        TagRepository tags(context.db);
        requireNoError(tags.insert(QStringLiteral("cascade-tag"), QString(), &seed.tagId));
        for (const qint64 articleId : seed.articleIds) {
            requireNoError(tags.attach(articleId, seed.tagId));
        }
        return seed;
    });
    future.waitForFinished();
    return future.result();
}

struct Snapshot {
    bool feedFound = false;
    QVector<bool> articleFound;
    int feedPageRows = -1;
    int globalPageRows = -1;
    QVector<int> searchHits;      // One per distinctive token, in article order.
    QVector<int> enclosureRows;   // enclosureCount() per article id.
    QVector<int> articleTagRows;  // tagsForArticle() size per article id.
    int tagScopeRows = -1;
    int tagRows = -1;
    int folderRows = -1;
    std::optional<StorageError> integrity;
};

Snapshot observe(StorageEngine& engine, const Seed& seed) {
    auto future = engine.submit(StoragePriority::Interactive,
                                [seed](StorageContext& context) {
                                    Snapshot snapshot;
                                    FeedRepository feeds(context.db);
                                    tide::Feed feed;
                                    bool found = false;
                                    requireNoError(feeds.get(seed.feedId, &feed, &found));
                                    snapshot.feedFound = found;

                                    ArticleRepository articles(context.db);
                                    ArticleQuery query;
                                    query.limit = kMaxPage;

                                    QVector<ArticleListItem> rows;
                                    query.scope = Scope::feed(seed.feedId);
                                    requireNoError(articles.page(query, PageFilter{}, &rows));
                                    snapshot.feedPageRows = static_cast<int>(rows.size());

                                    rows.clear();
                                    query.scope = Scope::all();
                                    requireNoError(articles.page(query, PageFilter{}, &rows));
                                    snapshot.globalPageRows = static_cast<int>(rows.size());

                                    for (int index = 0; index < seed.articleIds.size(); ++index) {
                                        query = ArticleQuery{};
                                        query.scope = Scope::search(tokenFor(index));
                                        query.sort = tide::SortOrder::RelevanceAsc;
                                        query.limit = kMaxPage;
                                        rows.clear();
                                        requireNoError(
                                                articles.page(query, PageFilter{}, &rows));
                                        snapshot.searchHits.append(
                                                static_cast<int>(rows.size()));
                                    }

                                    TagRepository tags(context.db);
                                    for (const qint64 articleId : seed.articleIds) {
                                        ArticleDetail article;
                                        bool articleFound = false;
                                        requireNoError(
                                                articles.detail(articleId, &article,
                                                                &articleFound));
                                        snapshot.articleFound.append(articleFound);

                                        int enclosures = 0;
                                        requireNoError(
                                                articles.enclosureCount(articleId, &enclosures));
                                        snapshot.enclosureRows.append(enclosures);

                                        QVector<tide::Tag> articleTags;
                                        requireNoError(
                                                tags.tagsForArticle(articleId, &articleTags));
                                        snapshot.articleTagRows.append(
                                                static_cast<int>(articleTags.size()));
                                    }

                                    query = ArticleQuery{};
                                    query.scope = Scope::tag(seed.tagId);
                                    query.limit = kMaxPage;
                                    rows.clear();
                                    requireNoError(articles.page(query, PageFilter{}, &rows));
                                    snapshot.tagScopeRows = static_cast<int>(rows.size());

                                    QVector<tide::Tag> allTags;
                                    requireNoError(tags.list(&allTags));
                                    snapshot.tagRows = static_cast<int>(allTags.size());

                                    QVector<Folder> folders;
                                    requireNoError(FolderRepository(context.db).list(&folders));
                                    snapshot.folderRows = static_cast<int>(folders.size());

                                    // Also runs the FTS5 check, which fails if the delete skipped the trigger.
                                    snapshot.integrity = context.db.integrityCheck();
                                    return snapshot;
                                });
    future.waitForFinished();
    return future.result();
}

std::optional<StorageError> removeFeed(StorageEngine& engine, qint64 feedId) {
    auto future = engine.submit(StoragePriority::Interactive, [feedId](StorageContext& context) {
        return FeedRepository(context.db).remove(feedId);
    });
    future.waitForFinished();
    return future.result();
}

bool feedExists(StorageEngine& engine, qint64 feedId) {
    auto future = engine.submit(StoragePriority::Interactive, [feedId](StorageContext& context) {
        tide::Feed feed;
        bool found = false;
        requireNoError(FeedRepository(context.db).get(feedId, &feed, &found));
        return found;
    });
    future.waitForFinished();
    return future.result();
}

}  // namespace

TEST_CASE("test_cascade_feed_delete_removes_every_child_row_and_keeps_fts_consistent",
          "[cascade]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    const Seed seed = seedFolderFeed(engine);
    REQUIRE(seed.articleIds.size() == kArticleCount);

    // Check the fixture first, so an empty seed cannot make the post-delete checks pass vacuously.
    const Snapshot before = observe(engine, seed);
    INFO(detail(before.integrity));
    CHECK(before.feedFound);
    CHECK(before.articleFound == QVector<bool>{true, true, true});
    CHECK(before.feedPageRows == kArticleCount);
    CHECK(before.globalPageRows == kArticleCount);
    CHECK(before.searchHits == QVector<int>{1, 1, 1});
    CHECK(before.enclosureRows == QVector<int>{1, 1, 1});
    CHECK(before.articleTagRows == QVector<int>{1, 1, 1});
    CHECK(before.tagScopeRows == kArticleCount);
    CHECK(before.tagRows == 1);
    CHECK(before.folderRows == 1);
    CHECK(before.integrity == std::nullopt);

    const auto removal = removeFeed(engine, seed.feedId);
    INFO(detail(removal));
    CHECK(removal == std::nullopt);

    const Snapshot after = observe(engine, seed);
    INFO(detail(after.integrity));
    CHECK(!after.feedFound);
    CHECK(after.articleFound == QVector<bool>{false, false, false});
    CHECK(after.feedPageRows == 0);
    CHECK(after.globalPageRows == 0);
    CHECK(after.searchHits == QVector<int>{0, 0, 0});
    // These are ON DELETE CASCADE edges; orphan rows here mean foreign keys were off.
    CHECK(after.enclosureRows == QVector<int>{0, 0, 0});
    CHECK(after.articleTagRows == QVector<int>{0, 0, 0});
    CHECK(after.tagScopeRows == 0);
    CHECK(after.tagRows == 1);
    CHECK(after.folderRows == 1);
    CHECK(after.integrity == std::nullopt);

    const auto second = removeFeed(engine, seed.feedId);
    INFO(detail(second));
    CHECK(second == std::nullopt);
    CHECK(!feedExists(engine, seed.feedId));

    engine.close();
}

TEST_CASE("test_cascade_tag_attach_reports_a_missing_article_and_stays_idempotent",
          "[cascade]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    auto future = engine.submit(StoragePriority::Interactive, [](StorageContext& context) {
        AttachProbe probe;
        const qint64 feedId = insertFeed(context, QStringLiteral("attach"), std::nullopt);
        const qint64 articleId = insertArticle(context, feedId, 0);
        TagRepository tags(context.db);
        qint64 tagId = 0;
        requireNoError(tags.insert(QStringLiteral("attach-tag"), QString(), &tagId));

        // Referencing a missing article is a foreign-key error, not an ignorable duplicate.
        probe.missingArticleErrored = tags.attach(articleId + 1000, tagId).has_value();

        requireNoError(tags.attach(articleId, tagId));
        requireNoError(tags.attach(articleId, tagId));
        QVector<tide::Tag> attached;
        requireNoError(tags.tagsForArticle(articleId, &attached));
        probe.attachedRows = static_cast<int>(attached.size());
        return probe;
    });
    future.waitForFinished();
    const AttachProbe probe = future.result();

    CHECK(probe.missingArticleErrored);
    CHECK(probe.attachedRows == 1);
    engine.close();
}

TEST_CASE("test_cascade_feed_delete_of_a_missing_row_reports_no_error", "[cascade]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    auto future = engine.submit(StoragePriority::Interactive, [](StorageContext& context) {
        return insertFeed(context, QStringLiteral("cascade"), std::nullopt);
    });
    future.waitForFinished();
    const qint64 feedId = future.result();

    CHECK(removeFeed(engine, feedId) == std::nullopt);
    const auto second = removeFeed(engine, feedId);
    // Deleting a missing row is not an error, so a repeated confirmation is safe.
    INFO(detail(second));
    CHECK(second == std::nullopt);
    CHECK(!feedExists(engine, feedId));

    engine.close();
}
