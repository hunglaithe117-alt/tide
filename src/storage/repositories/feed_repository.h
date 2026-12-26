// The `feed` table, and the only place its SQL lives.
//
// A repository is a value object over the storage thread's connection: constructing one binds
// it to a Database, calling a method prepares, binds, steps and finalizes inside that call. It
// never owns a connection and never allocates a QObject, so a command body can create one on
// the stack.
#pragma once

#include <QString>
#include <QVector>

#include <optional>

#include "core/types.h"
#include "storage/database.h"

namespace tide::storage {

// The channel-level facts a successful fetch writes back. `title` is the publisher's title
// only: `custom_title` is the user's and ingest never names it.
struct FeedMetadata {
    QString etag;
    QString lastModified;
    QString title;
    QString siteUrl;
    QString description;
    QString iconUrl;
    std::optional<int> ttlMinutes;  // The publisher's <ttl>; nullopt clears a stored one.
    qint64 fetchedAt = 0;   // Becomes last_fetch_at and last_success_at.
    qint64 nextFetchAt = 0;
};

// One failed attempt. The feed row and its fetch_log row are written together.
struct FeedFailure {
    qint64 startedAt = 0;
    qint64 finishedAt = 0;
    qint64 nextFetchAt = 0;
    int httpStatus = 0;
    qint64 byteCount = -1;
    QString error;
    bool countsAsStrike = true;  // False for a rate limit: the server is healthy.
    // Permanent client errors turn the feed off: at once (410), or on the third in a row.
    bool disableNow = false;
    bool isClientError = false;
};

// A feed's retention override. `nullopt` means "use retention.per_feed_default"; a non-null
// 0 means unlimited.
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

    // Counters and conditional-GET state after a fetch. Never writes custom_title. An empty
    // title/etag/last_modified/site_url keeps the stored value for title and clears it for the
    // two conditional-GET fields, because a 200 without an ETag means the stored validator is
    // stale.
    std::optional<StorageError> recordFetch(qint64 feedId, const FeedMetadata& metadata);

    // Enabled feeds due at `now`, most overdue first. A due time further ahead than any schedule can
    // set means the clock was moved back, so such feeds count as due too.
    std::optional<StorageError> due(qint64 now, int limit, QVector<tide::Feed>* out);

    // Makes every enabled feed due at `now`.
    std::optional<StorageError> markAllDue(qint64 now);

    // The 304 path: counters, schedule and one fetch_log row. Validators are kept.
    std::optional<StorageError> recordNotModified(qint64 feedId, qint64 startedAt,
                                                  qint64 finishedAt, qint64 nextFetchAt);

    // The failure path. `disabled` receives whether this failure turned the feed off. Does nothing
    // when the feed no longer exists.
    std::optional<StorageError> recordFailure(qint64 feedId, const FeedFailure& failure,
                                              bool* disabled);

    // Moves a feed to the address a permanent redirect named. When another feed already owns
    // `urlKey`, the feed row does not change, `conflictId` receives that feed's id and the
    // collision is remembered; otherwise it is 0.
    std::optional<StorageError> applyPermanentRedirect(qint64 feedId, const QString& url,
                                                       const QString& urlKey, qint64 now,
                                                       qint64* conflictId);

    // The feed that already owns the address `feedId` permanently moved to, or 0. Forgotten when
    // either feed is removed, when the feed's address changes, and when a later fetch succeeds
    // without running into it again.
    std::optional<StorageError> redirectConflict(qint64 feedId, qint64* existingFeedId);

    // Moves everything of `fromId` into `intoId` and removes `fromId`: posts `intoId` does not
    // have move over; for those it has, read and starred state, note and tags are added to its
    // copy. Feed tags and rules scoped to the feed move too. Call it inside a transaction.
    // `changed` receives the posts that moved or gained state, `removed` the dropped copies.
    std::optional<StorageError> mergeInto(qint64 fromId, qint64 intoId, QVector<qint64>* changed,
                                          QVector<qint64>* removed);

    // The user asked for this feed now: turns it back on and forgets errors and validators, so the
    // next request downloads the whole feed.
    std::optional<StorageError> resetForManualRefresh(qint64 feedId, qint64 now);

    // Records an icon check. An empty `icon` keeps the stored one: the check found nothing better.
    std::optional<StorageError> recordIcon(qint64 feedId, const QByteArray& icon,
                                           const QString& etag, qint64 checkedAt);

    // One row per feed, in id order.
    std::optional<StorageError> retentionLimits(QVector<FeedRetentionLimit>* out);

private:
    Database& db_;
};

}  // namespace tide::storage
