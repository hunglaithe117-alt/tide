// Changes to the user's subscriptions, folders and tags, for menus, dialogs and drag and drop.
//
// Every call returns at once and does its work in one transaction on the storage thread. The
// futures always finish with a result unless the engine closes first; views update from
// StorageSignals::feedsChanged.
#pragma once

#include <QFuture>
#include <QString>
#include <QVector>

#include <optional>

#include "core/types.h"
#include "storage/repositories/library_repository.h"
#include "storage/repositories/saved_search_repository.h"

namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

class FetchScheduler;
class SourceRegistry;

struct LibraryResult {
    QString error;  // User-facing. Empty on success.
    qint64 id = 0;  // The created row, or the one that already existed.
    bool existed = false;

    bool ok() const { return error.isEmpty(); }
};

// Everything the navigation lists show. Icons are the stored PNG bytes.
struct LibrarySnapshot {
    QVector<Feed> feeds;
    QVector<Folder> folders;
    QVector<Tag> tags;
    QVector<storage::SavedSearch> savedSearches;
    storage::LibraryCounts counts;
    QString error;
};

class Library {
public:
    // `engine` must outlive the object; so must `scheduler`, which may be null. New feeds are
    // fetched, and removed ones dropped, through it.
    Library(storage::StorageEngine& engine, FetchScheduler* scheduler);

    // Unsubscribing then also forgets the feed's secrets. `sources` must outlive the object.
    void setSecretStore(const SourceRegistry* sources) { sources_ = sources; }

    QFuture<LibrarySnapshot> snapshot();
    QFuture<storage::LibraryCounts> counts();

    // Subscribes and fetches at once. A feed with the same urlKey is reported with `existed` and
    // left alone. An empty urlKey is derived from the URL.
    QFuture<LibraryResult> addFeed(Feed feed);
    QFuture<LibraryResult> removeFeed(qint64 feedId);
    // Turns a switched-off feed back on, forgets its errors and fetches it.
    QFuture<LibraryResult> enableFeed(qint64 feedId);
    // An empty name returns to the publisher's title.
    QFuture<LibraryResult> renameFeed(qint64 feedId, const QString& name);
    // `index` counts among the new siblings; negative means the end.
    QFuture<LibraryResult> moveFeed(qint64 feedId, std::optional<qint64> folderId, int index = -1);
    QFuture<LibraryResult> setFeedTags(qint64 feedId, const QVector<qint64>& tagIds);
    QFuture<QVector<Tag>> feedTags(qint64 feedId);

    QFuture<LibraryResult> addFolder(const QString& name, std::optional<qint64> parentId);
    QFuture<LibraryResult> renameFolder(qint64 folderId, const QString& name);
    QFuture<LibraryResult> moveFolder(qint64 folderId, std::optional<qint64> parentId,
                                      int index = -1);
    QFuture<LibraryResult> removeFolder(qint64 folderId);
    QFuture<storage::FolderImpact> folderImpact(qint64 folderId);

    // Names are NFKC-normalised and trimmed; a name that differs only in case is the same tag.
    // `color` is "#rrggbb" or empty.
    QFuture<LibraryResult> addTag(const QString& name, const QString& color);
    QFuture<LibraryResult> updateTag(qint64 tagId, const QString& name, const QString& color);
    QFuture<LibraryResult> removeTag(qint64 tagId);
    // How many posts carry the tag.
    QFuture<int> tagPostCount(qint64 tagId);

    QFuture<LibraryResult> removeSavedSearch(qint64 id);

    static QString cleanName(const QString& name);
    static bool isColor(const QString& color);
    // Local midnight in epoch seconds.
    static qint64 todayStart();

private:
    storage::StorageEngine& engine_;
    FetchScheduler* const scheduler_;
    const SourceRegistry* sources_ = nullptr;
};

}  // namespace tide::services
