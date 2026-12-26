// Queries over feeds, folders and tags together: counts, ordering and what a deletion would take.
#pragma once

#include <QHash>
#include <QVector>
#include <QtGlobal>

#include <optional>

#include "core/types.h"
#include "storage/database.h"

namespace tide::storage {

struct LibraryCounts {
    QHash<qint64, int> unreadByFeed;  // Feeds without unread articles are absent.
    QHash<qint64, int> unreadByTag;
    int unreadToday = 0;
    int starred = 0;
};

// What deleting a folder does. Feeds survive and lose their folder.
struct FolderImpact {
    int subfolders = 0;
    int feeds = 0;
    int rules = 0;  // Rules scoped to the folder or a subfolder, deleted with it.
};

enum class PlaceResult { Placed, NotFound, IntoItself, TooDeep };

class LibraryRepository {
public:
    explicit LibraryRepository(Database& db);

    // `todayStart` is local midnight in epoch seconds.
    std::optional<StorageError> counts(qint64 todayStart, LibraryCounts* out);

    std::optional<StorageError> folderImpact(qint64 folderId, FolderImpact* out);

    // Moves a folder under `parentId` (nullopt: the top level) to `index` among its new siblings,
    // or to the end when `index` is negative. Siblings are renumbered 0..n-1. A move into the
    // folder itself or one of its subfolders, or past core::kMaxFolderDepth, writes nothing.
    // Run these inside a Transaction.
    std::optional<StorageError> placeFolder(qint64 folderId, std::optional<qint64> parentId,
                                            int index, PlaceResult* result);
    std::optional<StorageError> placeFeed(qint64 feedId, std::optional<qint64> folderId, int index,
                                          PlaceResult* result);

    std::optional<StorageError> renameFeed(qint64 feedId, const QString& customTitle);

    std::optional<StorageError> feedTags(qint64 feedId, QVector<tide::Tag>* out);
    // Replaces the feed's tags.
    std::optional<StorageError> setFeedTags(qint64 feedId, const QVector<qint64>& tagIds);

private:
    std::optional<StorageError> siblings(const char* sql, std::optional<qint64> parentId,
                                         QVector<qint64>* out);
    std::optional<StorageError> renumber(const char* sql, const QVector<qint64>& ids);

    Database& db_;
};

}  // namespace tide::storage
