// The `sync_dirty` and `sync_state` tables, and the merge between them and the articles and feeds.
//
// Tide finds local changes by comparing: `sync_state` remembers for every matched article and feed
// what the server and Tide last agreed on. A difference on the local side becomes a `sync_dirty`
// row, a difference on the remote side is applied. Changes made by the merge update both sides at
// once, so they can never come back as a new local change.
//
// Keys in `sync_state`:
//   account, cursor, last_success    plain values
//   feed/<url_key>    [stream id, label, feed id, feed created_at]
//   item/<article id> [remote id, read, starred, guid]; -1 where the state was never compared
//   wait/<remote id>  a remote item whose article Tide has not fetched yet
#pragma once

#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

#include "core/types.h"
#include "storage/database.h"

namespace tide::storage {

enum class SyncOp { Read, Unread, Star, Unstar, Subscribe, Unsubscribe, Folder };

struct SyncChange {
    qint64 id = 0;  // sync_dirty.id
    SyncOp op = SyncOp::Read;
    qint64 articleId = 0;
    QString remoteId;  // Article operations.
    // Feed operations.
    QString feedUrl;
    QString urlKey;
    QString streamId;  // Empty when the server has not named the feed yet.
    QString title;
    QString label;     // The folder name; empty for none.
    QString oldLabel;
};

struct SyncSubscription {
    QString streamId;
    QString url;
    QString title;
    QString siteUrl;
    QString label;
};

struct SyncItem {
    QString remoteId;
    QString streamId;
    QString url;
    QString guid;  // Empty on servers that do not report it.
    QString title;
};

// Ids listed by the server. When a list is not complete, a missing id says nothing.
struct SyncRemoteState {
    QSet<QString> unread;
    QSet<QString> starred;
    bool unreadComplete = false;
    bool starredComplete = false;
};

struct SyncReadState {
    bool read = false;
    qint64 readAt = 0;  // 0 = unknown.
};

// The one conflict rule for read state: read beats unread, and of two reads the newer one counts.
SyncReadState newestReadWins(const SyncReadState& local, const SyncReadState& remote);

// Methods that take `after` work through the table in pages: start with an empty string and pass
// what they return in `next` until it is empty.
class SyncRepository {
public:
    explicit SyncRepository(Database& db);

    // Forgets everything about the previous server when `account` is a different one.
    std::optional<StorageError> useAccount(const QString& account);

    std::optional<StorageError> value(const QString& key, QString* out);
    std::optional<StorageError> setValue(const QString& key, const QString& value);
    std::optional<StorageError> removeValue(const QString& key);

    std::optional<StorageError> pendingCount(int* count);
    // Oldest first, all of the same kind of operation. Empty when nothing can be pushed.
    std::optional<StorageError> nextBatch(int limit, QVector<SyncChange>* out);
    // The server has accepted `changes`.
    std::optional<StorageError> markPushed(const QVector<SyncChange>& changes);

    std::optional<StorageError> collectArticleChanges(const QString& after, int limit, qint64 now,
                                                      QString* next);
    // Deleted feeds become "unsubscribe", moved ones "folder".
    std::optional<StorageError> collectFeedChanges(qint64 now);

    // Adds feeds Tide lacks and queues those the server lacks. Never deletes a feed.
    std::optional<StorageError> mergeSubscriptions(const QVector<SyncSubscription>& remote,
                                                   qint64 now, bool* feedsChanged);

    // Links remote items to stored articles by guid, link, or a title that is unique in the feed.
    // Items without an article are kept for retryWaiting().
    std::optional<StorageError> linkItems(const QVector<SyncItem>& items, qint64 now);
    std::optional<StorageError> retryWaiting(const QString& after, int limit, qint64 now,
                                             QString* next);

    std::optional<StorageError> applyRemoteState(const SyncRemoteState& remote,
                                                 const QString& after, int limit, qint64 now,
                                                 QVector<qint64>* changedIds, QString* next);

private:
    struct FeedLink;
    struct LocalFeed;

    std::optional<StorageError> execute(const char* sql, const QVector<QVariant>& binds,
                                        const char* context);
    std::optional<StorageError> enqueueArticle(SyncOp op, qint64 articleId, qint64 now);
    std::optional<StorageError> enqueueFeed(const SyncChange& change, qint64 now);
    std::optional<StorageError> feedLinks(QVector<FeedLink>* out);
    std::optional<StorageError> writeFeedLink(const FeedLink& link);
    std::optional<StorageError> localFeeds(QVector<LocalFeed>* out);
    std::optional<StorageError> pendingFeedOps(QSet<QString>* unsubscribes, QSet<QString>* others);
    std::optional<StorageError> folderNamed(const QString& name, qint64 now,
                                            std::optional<qint64>* id);

    Database& db_;
};

}  // namespace tide::storage
