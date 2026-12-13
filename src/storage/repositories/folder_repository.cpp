#include "storage/repositories/folder_repository.h"

#include <QByteArray>

#include <array>

#include "storage/repositories/statement.h"

namespace tide::storage {

FolderRepository::FolderRepository(Database& db) : db_(db) {}

std::optional<StorageError> FolderRepository::insert(const tide::Folder& folder, qint64* id) {
    Statement statement(db_,
                        "INSERT INTO folder (parent_id, name, position, created_at) "
                        "VALUES (?1, ?2, ?3, ?4)",
                        "folder insert");
    if (auto failure = statement.failure()) {
        return failure;
    }
    const std::array<std::optional<StorageError>, 4> binds{
        folder.parentId.has_value() ? statement.bind(1, folder.parentId.value())
                                    : statement.bindNull(1),
        statement.bind(2, folder.name),
        statement.bind(3, folder.position),
        statement.bind(4, folder.createdAt),
    };
    for (const auto& failure : binds) {
        if (failure.has_value()) {
            return failure;
        }
    }
    bool row = false;
    if (auto failure = statement.step(&row)) {
        return failure;
    }
    *id = lastInsertRowId(db_);
    return std::nullopt;
}

std::optional<StorageError> FolderRepository::rename(qint64 folderId, const QString& name) {
    Statement statement(db_, "UPDATE folder SET name = ?1 WHERE id = ?2", "folder rename");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, name)) {
        return failure;
    }
    if (auto failure = statement.bind(2, folderId)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> FolderRepository::move(qint64 folderId, std::optional<qint64> parentId,
                                                   int position) {
    Statement statement(db_,
                        "UPDATE folder SET parent_id = ?1, position = ?2 WHERE id = ?3",
                        "folder move");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = parentId.has_value() ? statement.bind(1, parentId.value())
                                            : statement.bindNull(1)) {
        return failure;
    }
    if (auto failure = statement.bind(2, position)) {
        return failure;
    }
    if (auto failure = statement.bind(3, folderId)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> FolderRepository::remove(qint64 folderId) {
    Statement statement(db_, "DELETE FROM folder WHERE id = ?1", "folder delete");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, folderId)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> FolderRepository::list(QVector<tide::Folder>* out) {
    Statement statement(db_,
                        "SELECT id, parent_id, name, position, created_at FROM folder "
                        "ORDER BY parent_id IS NOT NULL, COALESCE(parent_id, 0), position, "
                        "name COLLATE NOCASE, id",
                        "folder list");
    if (auto failure = statement.failure()) {
        return failure;
    }
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) {
            return failure;
        }
        if (!row) {
            break;
        }
        tide::Folder folder;
        folder.id = statement.integer64(0);
        folder.parentId = statement.isNull(1) ? std::nullopt
                                              : std::optional<qint64>(statement.integer64(1));
        folder.name = statement.text(2);
        folder.position = statement.integer(3);
        folder.createdAt = statement.integer64(4);
        out->append(folder);
    }
    return std::nullopt;
}

std::optional<StorageError> FolderRepository::descendantIds(qint64 folderId, bool recursive,
                                                            QVector<qint64>* out) {
    if (!recursive) {
        Statement exists(db_, "SELECT id FROM folder WHERE id = ?1", "folder descendant ids");
        if (auto failure = exists.failure()) {
            return failure;
        }
        if (auto failure = exists.bind(1, folderId)) {
            return failure;
        }
        bool row = false;
        if (auto failure = exists.step(&row)) {
            return failure;
        }
        if (row) {
            out->append(folderId);
        }
        return std::nullopt;
    }

    // Same shape as the page query's CTE, so the two cannot disagree about which folders a view
    // contains.
    Statement statement(
            db_,
            QByteArray("WITH RECURSIVE tree(id, depth) AS ("
                       "  SELECT id, 0 FROM folder WHERE id = ?1"
                       "  UNION ALL"
                       "  SELECT f.id, t.depth + 1 FROM folder f JOIN tree t ON f.parent_id = t.id"
                       "  WHERE t.depth < ")
                    + QByteArray::number(tide::core::kMaxFolderDepth)
                    + ") SELECT id FROM tree",
            "folder descendant ids");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, folderId)) {
        return failure;
    }
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) {
            return failure;
        }
        if (!row) {
            break;
        }
        out->append(statement.integer64(0));
    }
    return std::nullopt;
}

}  // namespace tide::storage
