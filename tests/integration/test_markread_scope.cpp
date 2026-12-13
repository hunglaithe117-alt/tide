// 02 §5.5 — the row predicate a mark-read builds from a scope or a view filter.
//
// These are the failures that are invisible in the UI: a recursive folder that marks the wrong
// feeds read, and a Starred / Feed×Starred view that marks the whole database read. Both assert
// the *unmarked* rows as well, because "the right rows were marked" alone passes when every row
// was marked.
#include <catch2/catch_test_macros.hpp>

#include <QTemporaryDir>
#include <QVector>

#include <optional>

#include "core/hash.h"
#include "core/types.h"
#include "storage/database.h"
#include "storage/migration_runner.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/ingest.h"
#include "storage/repositories/query_builder.h"

using tide::ArticleDetail;
using tide::IngestDelta;
using tide::Scope;
using tide::storage::ArticleRepository;
using tide::storage::Database;
using tide::storage::FeedRepository;
using tide::storage::FolderRepository;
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

qint64 addFeed(Database& db, const QString& urlKey, std::optional<qint64> folderId = std::nullopt) {
    FeedRepository feeds(db);
    tide::Feed feed;
    feed.url = QStringLiteral("https://example.test/") + urlKey;
    feed.urlKey = urlKey;
    feed.title = QStringLiteral("Feed %1").arg(urlKey);
    feed.folderId = folderId;
    feed.createdAt = kNow;
    feed.updatedAt = kNow;
    qint64 id = 0;
    const auto failure = feeds.insert(feed, &id);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    return id;
}

qint64 addFolder(Database& db, const QString& name) {
    FolderRepository folders(db);
    tide::Folder folder;
    folder.name = name;
    folder.position = 0;
    folder.createdAt = kNow;
    qint64 id = 0;
    const auto failure = folders.insert(folder, &id);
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

void setStarred(Database& db, const QVector<qint64>& ids, bool starred) {
    ArticleRepository articles(db);
    for (const qint64 id : ids) {
        const auto failure = articles.setStarred(id, starred);
        INFO(detail(failure));
        REQUIRE(failure == std::nullopt);
    }
}

}  // namespace

TEST_CASE("test_markread_recursive_folder_marks_only_feeds_inside_the_subtree", "[markread_scope]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());

    // Creation order matters: the outside feed gets id 1, so the folder it must NOT follow also
    // gets id 1. The buggy predicate (feed_id IN tree) matched the outside feed instead.
    const qint64 outside = addFeed(*db, QStringLiteral("outside"));
    const qint64 parent = addFolder(*db, QStringLiteral("Parent"));
    const qint64 child = addFolder(*db, QStringLiteral("Child"));
    FolderRepository folders(*db);
    REQUIRE(folders.move(child, parent, 0) == std::nullopt);
    const qint64 inside = addFeed(*db, QStringLiteral("inside"), child);

    const QVector<qint64> outsideIds = ingest(*db, outside, QStringLiteral("out"), 2);
    const QVector<qint64> insideIds = ingest(*db, inside, QStringLiteral("in"), 2);

    ArticleRepository articles(*db);
    QVector<qint64> marked;
    REQUIRE(articles.markRead(Scope::folder(parent, true), PageFilter{}, kNow + 5, &marked) ==
            std::nullopt);
    REQUIRE(marked.size() == 2);

    for (const qint64 id : insideIds) {
        REQUIRE(readDetail(*db, id).isRead);
    }
    for (const qint64 id : outsideIds) {
        REQUIRE_FALSE(readDetail(*db, id).isRead);
    }
    REQUIRE(db->close() == std::nullopt);
}

TEST_CASE("test_markread_starred_scope_marks_only_starred_rows", "[markread_scope]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());

    const qint64 feed = addFeed(*db, QStringLiteral("f"));
    const QVector<qint64> ids = ingest(*db, feed, QStringLiteral("a"), 3);
    setStarred(*db, {ids.at(0)}, true);

    ArticleRepository articles(*db);
    QVector<qint64> marked;
    REQUIRE(articles.markRead(Scope::starred(), PageFilter{}, kNow + 5, &marked) == std::nullopt);

    REQUIRE(marked.size() == 1);
    REQUIRE(marked.at(0) == ids.at(0));
    REQUIRE(readDetail(*db, ids.at(1)).isRead == false);
    REQUIRE(readDetail(*db, ids.at(2)).isRead == false);
    REQUIRE(db->close() == std::nullopt);
}

TEST_CASE("test_markread_feed_with_starred_filter_marks_only_starred_rows", "[markread_scope]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());

    const qint64 feed = addFeed(*db, QStringLiteral("f"));
    const qint64 other = addFeed(*db, QStringLiteral("g"));
    const QVector<qint64> ids = ingest(*db, feed, QStringLiteral("a"), 3);
    const QVector<qint64> otherIds = ingest(*db, other, QStringLiteral("b"), 1);
    setStarred(*db, {ids.at(2)}, true);

    PageFilter starredFeed;
    starredFeed.starredOnly = true;

    ArticleRepository articles(*db);
    QVector<qint64> marked;
    REQUIRE(articles.markRead(Scope::feed(feed), starredFeed, kNow + 5, &marked) == std::nullopt);

    REQUIRE(marked.size() == 1);
    REQUIRE(marked.at(0) == ids.at(2));
    REQUIRE_FALSE(readDetail(*db, ids.at(0)).isRead);
    REQUIRE_FALSE(readDetail(*db, ids.at(1)).isRead);
    REQUIRE_FALSE(readDetail(*db, otherIds.at(0)).isRead);
    REQUIRE(db->close() == std::nullopt);
}
