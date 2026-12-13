// The `folder` table and the descendant walk (02 §5.1, 05 §2).
//
// Folders form a tree through parent_id with ON DELETE CASCADE, and the schema refuses a
// self-parent and a duplicate name inside one parent. The repository does not re-implement those
// rules: it issues the statement and reports the constraint the database raised.
#pragma once

#include <QVector>

#include <optional>

#include "core/types.h"
#include "storage/database.h"

namespace tide::storage {

class FolderRepository {
public:
    explicit FolderRepository(Database& db);

    std::optional<StorageError> insert(const tide::Folder& folder, qint64* id);

    std::optional<StorageError> rename(qint64 folderId, const QString& name);

    // `parentId` nullopt moves the folder to the root. The caller enforces the depth cap when it
    // reparents (05 §2); this only writes the column.
    std::optional<StorageError> move(qint64 folderId, std::optional<qint64> parentId,
                                     int position);

    // ON DELETE CASCADE removes descendants and feeds' folder references become NULL
    // (feed.folder_id is ON DELETE SET NULL), so no feed is deleted with its folder.
    std::optional<StorageError> remove(qint64 folderId);

    // Tree order: parent, then the user's position, then name.
    std::optional<StorageError> list(QVector<tide::Folder>* out);

    // The folder itself, plus every descendant when `recursive`. Depth is capped at
    // core::kMaxFolderDepth by the same CTE the page query uses, so a tree deeper than the cap
    // is truncated here as it is there — the UI's reparenting limit is that same cap.
    std::optional<StorageError> descendantIds(qint64 folderId, bool recursive,
                                              QVector<qint64>* out);

private:
    Database& db_;
};

}  // namespace tide::storage
