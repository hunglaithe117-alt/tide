#include "storage/repositories/library_repository.h"

#include <QSet>

#include <algorithm>

#include "storage/repositories/folder_repository.h"
#include "storage/repositories/statement.h"

namespace tide::storage {
namespace {

using Failure = std::optional<StorageError>;

Failure bindOptional(Statement& statement, int index, std::optional<qint64> value) {
    return value ? statement.bind(index, *value) : statement.bindNull(index);
}

Failure run(Statement& statement) {
    if (auto failure = statement.failure()) return failure;
    bool row = false;
    return statement.step(&row);
}

Failure countBy(Database& db, const char* sql, QHash<qint64, int>* out) {
    Statement statement(db, sql, "library counts");
    if (auto failure = statement.failure()) return failure;
    bool row = false;
    while (true) {
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        out->insert(statement.integer64(0), statement.integer(1));
    }
}

int insertionIndex(int index, qsizetype count) {
    return index < 0 || index > count ? static_cast<int>(count) : index;
}

}  // namespace

LibraryRepository::LibraryRepository(Database& db) : db_(db) {}

Failure LibraryRepository::counts(qint64 todayStart, LibraryCounts* out) {
    if (auto failure = countBy(db_,
                               "SELECT feed_id, COUNT(*) FROM article "
                               "WHERE is_read = 0 AND is_hidden = 0 GROUP BY feed_id",
                               &out->unreadByFeed)) {
        return failure;
    }
    if (auto failure = countBy(db_,
                               "SELECT t.tag_id, COUNT(*) FROM article_tag t "
                               "JOIN article a ON a.id = t.article_id "
                               "WHERE a.is_read = 0 AND a.is_hidden = 0 GROUP BY t.tag_id",
                               &out->unreadByTag)) {
        return failure;
    }
    Statement totals(db_,
                     "SELECT (SELECT COUNT(*) FROM article WHERE is_read = 0 AND is_hidden = 0 "
                     "AND published_at >= ?1), "
                     "(SELECT COUNT(*) FROM article WHERE is_starred = 1 AND is_hidden = 0)",
                     "library totals");
    if (auto failure = totals.failure()) return failure;
    if (auto failure = totals.bind(1, todayStart)) return failure;
    bool row = false;
    if (auto failure = totals.step(&row)) return failure;
    out->unreadToday = totals.integer(0);
    out->starred = totals.integer(1);
    return std::nullopt;
}

Failure LibraryRepository::folderImpact(qint64 folderId, FolderImpact* out) {
    Statement statement(db_,
                        "WITH RECURSIVE sub(id) AS (SELECT ?1 UNION "
                        "SELECT f.id FROM folder f JOIN sub ON f.parent_id = sub.id) "
                        "SELECT (SELECT COUNT(*) - 1 FROM sub), "
                        "(SELECT COUNT(*) FROM feed WHERE folder_id IN (SELECT id FROM sub)), "
                        "(SELECT COUNT(*) FROM rule WHERE scope_folder_id IN (SELECT id FROM sub))",
                        "folder impact");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, folderId)) return failure;
    bool row = false;
    if (auto failure = statement.step(&row)) return failure;
    out->subfolders = statement.integer(0);
    out->feeds = statement.integer(1);
    out->rules = statement.integer(2);
    return std::nullopt;
}

Failure LibraryRepository::siblings(const char* sql, std::optional<qint64> parentId,
                                    QVector<qint64>* out) {
    Statement statement(db_, sql, "library siblings");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = bindOptional(statement, 1, parentId)) return failure;
    bool row = false;
    while (true) {
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        out->append(statement.integer64(0));
    }
}

Failure LibraryRepository::renumber(const char* sql, const QVector<qint64>& ids) {
    for (int i = 0; i < ids.size(); ++i) {
        Statement statement(db_, sql, "library order");
        if (auto failure = statement.failure()) return failure;
        if (auto failure = statement.bind(1, i)) return failure;
        if (auto failure = statement.bind(2, ids[i])) return failure;
        if (auto failure = run(statement)) return failure;
    }
    return std::nullopt;
}

Failure LibraryRepository::placeFolder(qint64 folderId, std::optional<qint64> parentId, int index,
                                       PlaceResult* result) {
    QVector<Folder> folders;
    if (auto failure = FolderRepository(db_).list(&folders)) return failure;
    QHash<qint64, std::optional<qint64>> parentOf;
    for (const Folder& folder : folders) parentOf.insert(folder.id, folder.parentId);
    *result = PlaceResult::NotFound;
    if (!parentOf.contains(folderId) || (parentId && !parentOf.contains(*parentId))) {
        return std::nullopt;
    }

    int parentDepth = 0;
    for (std::optional<qint64> at = parentId; at; at = parentOf.value(*at)) {
        if (*at == folderId) {
            *result = PlaceResult::IntoItself;
            return std::nullopt;
        }
        // The bound also ends the walk if the table already holds a cycle.
        if (++parentDepth >= core::kMaxFolderDepth) {
            *result = PlaceResult::TooDeep;
            return std::nullopt;
        }
    }
    int height = 1;
    for (const Folder& folder : folders) {
        int distance = 1;
        std::optional<qint64> at = folder.id;
        while (at && *at != folderId && distance <= core::kMaxFolderDepth) {
            at = parentOf.value(*at);
            ++distance;
        }
        if (at && *at == folderId) height = std::max(height, distance);
    }
    if (parentDepth + height > core::kMaxFolderDepth) {
        *result = PlaceResult::TooDeep;
        return std::nullopt;
    }

    QVector<qint64> order;
    if (auto failure = siblings("SELECT id FROM folder WHERE parent_id IS ?1 "
                                "ORDER BY position, name COLLATE NOCASE, id",
                                parentId, &order)) {
        return failure;
    }
    order.removeAll(folderId);
    order.insert(insertionIndex(index, order.size()), folderId);

    Statement move(db_, "UPDATE folder SET parent_id = ?1 WHERE id = ?2", "folder move");
    if (auto failure = move.failure()) return failure;
    if (auto failure = bindOptional(move, 1, parentId)) return failure;
    if (auto failure = move.bind(2, folderId)) return failure;
    if (auto failure = run(move)) return failure;
    *result = PlaceResult::Placed;
    return renumber("UPDATE folder SET position = ?1 WHERE id = ?2", order);
}

Failure LibraryRepository::placeFeed(qint64 feedId, std::optional<qint64> folderId, int index,
                                     PlaceResult* result) {
    QVector<qint64> order;
    if (auto failure = siblings("SELECT id FROM feed WHERE folder_id IS ?1 "
                                "ORDER BY position, COALESCE(custom_title, title) COLLATE NOCASE, id",
                                folderId, &order)) {
        return failure;
    }
    order.removeAll(feedId);
    order.insert(insertionIndex(index, order.size()), feedId);

    Statement move(db_, "UPDATE feed SET folder_id = ?1 WHERE id = ?2", "feed move");
    if (auto failure = move.failure()) return failure;
    if (auto failure = bindOptional(move, 1, folderId)) return failure;
    if (auto failure = move.bind(2, feedId)) return failure;
    if (auto failure = run(move)) return failure;
    if (changesOnConnection(db_) == 0) {
        *result = PlaceResult::NotFound;
        return std::nullopt;
    }
    *result = PlaceResult::Placed;
    return renumber("UPDATE feed SET position = ?1 WHERE id = ?2", order);
}

Failure LibraryRepository::renameFeed(qint64 feedId, const QString& customTitle) {
    Statement statement(db_, "UPDATE feed SET custom_title = ?1 WHERE id = ?2", "feed rename");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = customTitle.isEmpty() ? statement.bindNull(1)
                                             : statement.bind(1, customTitle)) {
        return failure;
    }
    if (auto failure = statement.bind(2, feedId)) return failure;
    return run(statement);
}

Failure LibraryRepository::feedTags(qint64 feedId, QVector<Tag>* out) {
    Statement statement(db_,
                        "SELECT t.id, t.name, t.color FROM feed_tag f JOIN tag t ON t.id = f.tag_id "
                        "WHERE f.feed_id = ?1 ORDER BY t.name",
                        "feed tags");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, feedId)) return failure;
    bool row = false;
    while (true) {
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        out->append(Tag{statement.integer64(0), statement.text(1), statement.text(2)});
    }
}

Failure LibraryRepository::setFeedTags(qint64 feedId, const QVector<qint64>& tagIds) {
    Statement clear(db_, "DELETE FROM feed_tag WHERE feed_id = ?1", "feed tags clear");
    if (auto failure = clear.failure()) return failure;
    if (auto failure = clear.bind(1, feedId)) return failure;
    if (auto failure = run(clear)) return failure;
    for (const qint64 tagId : QSet<qint64>(tagIds.begin(), tagIds.end())) {
        Statement add(db_, "INSERT INTO feed_tag (feed_id, tag_id) VALUES (?1, ?2)", "feed tag add");
        if (auto failure = add.failure()) return failure;
        if (auto failure = add.bind(1, feedId)) return failure;
        if (auto failure = add.bind(2, tagId)) return failure;
        if (auto failure = run(add)) return failure;
    }
    return std::nullopt;
}

}  // namespace tide::storage
