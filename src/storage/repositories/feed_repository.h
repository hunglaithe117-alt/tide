// The `feed` table, and the only place its SQL lives (02 §1, §5.4 step 4).
//
// A repository is a value object over the storage thread's connection: constructing one binds it
// to a Database, calling a method prepares, binds, steps and finalizes inside that call. It never
// owns a connection and never allocates a QObject, so a command body can create one on the stack.
#pragma once

#include <QString>
#include <QVector>

#include <optional>

#include "core/types.h"
#include "storage/database.h"

namespace tide::storage {

// 02 §5.4 step 4 — the channel-level facts a successful fetch writes back. `title` is the
// publisher's title only: `custom_title` is the user's and ingest never names it.
struct FeedMetadata {
    QString etag;
    QString lastModified;
    QString title;
    QString siteUrl;
    qint64 fetchedAt = 0;   // Becomes last_fetch_at and last_success_at.
    qint64 nextFetchAt = 0;
};

// 02 §6.1 — a feed's per-feed override. `nullopt` means "use retention.per_feed_default";
// a non-null 0 means unlimited.
struct FeedRetentionLimit {
    qint64 feedId = 0;
    std::optional<int> limit;
};

class FeedRepository {
public:
    explicit FeedRepository(Database& db);

    // Returns the assigned id. url_key is UNIQUE, so a duplicate subscription fails here rather
    // than silently creating a second row.
    std::optional<StorageError> insert(const tide::Feed& feed, qint64* id);

    // Updates every user-editable column. Ingest uses recordFetch() instead, which cannot touch
    // custom_title, folder_id or disabled.
    std::optional<StorageError> update(const tide::Feed& feed);

    std::optional<StorageError> remove(qint64 feedId);

    // False with no error when the row does not exist.
    std::optional<StorageError> get(qint64 feedId, tide::Feed* out, bool* found);
    std::optional<StorageError> byUrlKey(const QString& urlKey, tide::Feed* out, bool* found);

    // Sidebar order: folder, then position, then title.
    std::optional<StorageError> list(QVector<tide::Feed>* out);

    // 02 §5.4 step 4 — counters and conditional-GET state after a fetch. Never writes
    // custom_title. An empty title/etag/last_modified/site_url keeps the stored value for title
    // and clears it for the two conditional-GET fields, because a 200 without an ETag means the
    // stored validator is stale.
    std::optional<StorageError> recordFetch(qint64 feedId, const FeedMetadata& metadata);

    // 02 §6.1 — one row per feed, in id order.
    std::optional<StorageError> retentionLimits(QVector<FeedRetentionLimit>* out);

private:
    Database& db_;
};

}  // namespace tide::storage
