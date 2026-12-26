#include "storage/repositories/feed_repository.h"

#include <QStringList>

#include <array>

#include "storage/repositories/fetch_log_repository.h"
#include "storage/repositories/statement.h"
#include "storage/repositories/transaction.h"

namespace tide::storage {
namespace {

using tide::Feed;
using tide::SourceKind;

// The on-disk spelling of feed.source_kind, checked by the schema's CHECK constraint. Closed
// on purpose: the value is written as text, so an out-of-range enum must not reach SQL.
const char* sourceKindText(SourceKind kind) {
    switch (kind) {
        case SourceKind::Rss:
            return "rss";
        case SourceKind::YouTube:
            return "youtube";
        case SourceKind::Mastodon:
            return "mastodon";
        case SourceKind::Bluesky:
            return "bluesky";
        case SourceKind::Telegram:
            return "telegram";
        case SourceKind::GoogleNews:
            return "google_news";
        case SourceKind::HtmlScrape:
            return "html_scrape";
        case SourceKind::Imap:
            return "imap";
    }
    return "rss";
}

SourceKind sourceKindFromText(const QString& text) {
    if (text == QLatin1String("youtube")) return SourceKind::YouTube;
    if (text == QLatin1String("mastodon")) return SourceKind::Mastodon;
    if (text == QLatin1String("bluesky")) return SourceKind::Bluesky;
    if (text == QLatin1String("telegram")) return SourceKind::Telegram;
    if (text == QLatin1String("google_news")) return SourceKind::GoogleNews;
    if (text == QLatin1String("html_scrape")) return SourceKind::HtmlScrape;
    if (text == QLatin1String("imap")) return SourceKind::Imap;
    return SourceKind::Rss;
}

const char* kFeedColumns =
        "id, url, url_key, site_url, title, custom_title, description, icon_url, icon_blob, "
        "icon_etag, icon_fetched_at, folder_id, source_kind, source_config_json, ttl_minutes, "
        "poll_interval_minutes, etag, last_modified, last_fetch_at, last_success_at, "
        "next_fetch_at, error_count, last_error, disabled, notify_new, retention_override, "
        "position, created_at, updated_at";

// Nullable text: NULL is how the schema spells "unset", and an empty QString means the same
// thing to every consumer (displayTitle, the conditional-GET state), so it is stored as NULL.
std::optional<StorageError> bindOptionalText(Statement& statement, int index,
                                            const QString& value) {
    if (value.isEmpty()) {
        return statement.bindNull(index);
    }
    return statement.bind(index, value);
}

std::optional<StorageError> bindOptionalInt(Statement& statement, int index,
                                            const std::optional<int>& value) {
    if (!value.has_value()) {
        return statement.bindNull(index);
    }
    return statement.bind(index, value.value());
}

void readFeed(const Statement& statement, Feed* out) {
    out->id = statement.integer64(0);
    out->url = statement.text(1);
    out->urlKey = statement.text(2);
    out->siteUrl = statement.text(3);
    out->title = statement.text(4);
    out->customTitle = statement.text(5);
    out->description = statement.text(6);
    out->iconUrl = statement.text(7);
    out->iconBlob = statement.blob(8);
    out->iconEtag = statement.text(9);
    out->iconFetchedAt = statement.integer64(10);
    out->folderId = statement.isNull(11) ? std::nullopt
                                         : std::optional<qint64>(statement.integer64(11));
    out->sourceKind = sourceKindFromText(statement.text(12));
    out->sourceConfigJson = statement.text(13);
    out->ttlMinutes = statement.isNull(14)
                              ? std::nullopt
                              : std::optional<int>(statement.integer(14));
    out->pollIntervalMinutes = statement.isNull(15)
                                       ? std::nullopt
                                       : std::optional<int>(statement.integer(15));
    out->etag = statement.text(16);
    out->lastModified = statement.text(17);
    out->lastFetchAt = statement.integer64(18);
    out->lastSuccessAt = statement.integer64(19);
    out->nextFetchAt = statement.integer64(20);
    out->errorCount = statement.integer(21);
    out->lastError = statement.text(22);
    out->disabled = statement.boolean(23);
    out->notifyNew = statement.boolean(24);
    out->retentionOverride = statement.isNull(25)
                                     ? std::nullopt
                                     : std::optional<int>(statement.integer(25));
    out->position = statement.integer(26);
    out->createdAt = statement.integer64(27);
    out->updatedAt = statement.integer64(28);
}

std::optional<StorageError> runOnce(Statement& statement, const QVector<QVariant>& values) {
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bindAll(values)) return failure;
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> forgetRedirectConflict(Database& db, qint64 feedId) {
    Statement statement(db, "DELETE FROM feed_redirect_conflict WHERE feed_id = ?1",
                        "feed redirect conflict clear");
    return runOnce(statement, {feedId});
}

std::optional<StorageError> collectIds(Database& db, const char* sql,
                                       const QVector<QVariant>& values, QVector<qint64>* out) {
    Statement statement(db, sql, "feed merge select");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bindAll(values)) return failure;
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        out->append(statement.integer64(0));
    }
}

}  // namespace

FeedRepository::FeedRepository(Database& db) : db_(db) {}

std::optional<StorageError> FeedRepository::insert(const Feed& feed, qint64* id) {
    Statement statement(
            db_,
            "INSERT INTO feed (url, url_key, site_url, title, custom_title, description, "
            "icon_url, icon_blob, icon_etag, icon_fetched_at, folder_id, source_kind, "
            "source_config_json, ttl_minutes, poll_interval_minutes, etag, last_modified, "
            "last_fetch_at, last_success_at, next_fetch_at, error_count, last_error, disabled, "
            "notify_new, retention_override, position, created_at, updated_at) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, "
            "?17, ?18, ?19, ?20, ?21, ?22, ?23, ?24, ?25, ?26, ?27, ?28)",
            "feed insert");
    if (auto failure = statement.failure()) {
        return failure;
    }

    const std::array<std::optional<StorageError>, 28> binds{
        statement.bind(1, feed.url),
        bindOptionalText(statement, 2, feed.urlKey),
        bindOptionalText(statement, 3, feed.siteUrl),
        statement.bind(4, feed.title),
        bindOptionalText(statement, 5, feed.customTitle),
        bindOptionalText(statement, 6, feed.description),
        bindOptionalText(statement, 7, feed.iconUrl),
        feed.iconBlob.isEmpty() ? statement.bindNull(8) : statement.bind(8, feed.iconBlob),
        bindOptionalText(statement, 9, feed.iconEtag),
        feed.iconFetchedAt == 0 ? statement.bindNull(10) : statement.bind(10, feed.iconFetchedAt),
        feed.folderId.has_value() ? statement.bind(11, feed.folderId.value())
                                  : statement.bindNull(11),
        statement.bind(12, QString::fromLatin1(sourceKindText(feed.sourceKind))),
        bindOptionalText(statement, 13, feed.sourceConfigJson),
        bindOptionalInt(statement, 14, feed.ttlMinutes),
        bindOptionalInt(statement, 15, feed.pollIntervalMinutes),
        bindOptionalText(statement, 16, feed.etag),
        bindOptionalText(statement, 17, feed.lastModified),
        feed.lastFetchAt == 0 ? statement.bindNull(18) : statement.bind(18, feed.lastFetchAt),
        feed.lastSuccessAt == 0 ? statement.bindNull(19) : statement.bind(19, feed.lastSuccessAt),
        statement.bind(20, feed.nextFetchAt),
        statement.bind(21, feed.errorCount),
        bindOptionalText(statement, 22, feed.lastError),
        statement.bind(23, feed.disabled),
        statement.bind(24, feed.notifyNew),
        bindOptionalInt(statement, 25, feed.retentionOverride),
        statement.bind(26, feed.position),
        statement.bind(27, feed.createdAt),
        statement.bind(28, feed.updatedAt),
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
    if (row) {
        return StorageError{StorageErrorCode::Statement,
                            QStringLiteral("feed insert returned a row"), "feed insert"};
    }
    *id = lastInsertRowId(db_);
    return std::nullopt;
}

std::optional<StorageError> FeedRepository::update(const Feed& feed) {
    // A new address is a new question: the old collision says nothing about it.
    Statement moved(db_,
                    "DELETE FROM feed_redirect_conflict WHERE feed_id = ?1 AND EXISTS "
                    "(SELECT 1 FROM feed WHERE id = ?1 AND url_key <> ?2)",
                    "feed redirect conflict moved");
    if (auto failure = runOnce(moved, {feed.id, feed.urlKey})) return failure;
    Statement statement(
            db_,
            "UPDATE feed SET url = ?1, url_key = ?2, site_url = ?3, title = ?4, "
            "custom_title = ?5, description = ?6, icon_url = ?7, icon_blob = ?8, "
            "icon_etag = ?9, icon_fetched_at = ?10, folder_id = ?11, source_kind = ?12, "
            "source_config_json = ?13, ttl_minutes = ?14, poll_interval_minutes = ?15, "
            "etag = ?16, last_modified = ?17, last_fetch_at = ?18, last_success_at = ?19, "
            "next_fetch_at = ?20, error_count = ?21, last_error = ?22, disabled = ?23, "
            "notify_new = ?24, retention_override = ?25, position = ?26, updated_at = ?27 "
            "WHERE id = ?28",
            "feed update");
    if (auto failure = statement.failure()) {
        return failure;
    }

    const std::array<std::optional<StorageError>, 28> binds{
        statement.bind(1, feed.url),
        statement.bind(2, feed.urlKey),
        bindOptionalText(statement, 3, feed.siteUrl),
        statement.bind(4, feed.title),
        bindOptionalText(statement, 5, feed.customTitle),
        bindOptionalText(statement, 6, feed.description),
        bindOptionalText(statement, 7, feed.iconUrl),
        feed.iconBlob.isEmpty() ? statement.bindNull(8) : statement.bind(8, feed.iconBlob),
        bindOptionalText(statement, 9, feed.iconEtag),
        feed.iconFetchedAt == 0 ? statement.bindNull(10) : statement.bind(10, feed.iconFetchedAt),
        feed.folderId.has_value() ? statement.bind(11, feed.folderId.value())
                                  : statement.bindNull(11),
        statement.bind(12, QString::fromLatin1(sourceKindText(feed.sourceKind))),
        bindOptionalText(statement, 13, feed.sourceConfigJson),
        bindOptionalInt(statement, 14, feed.ttlMinutes),
        bindOptionalInt(statement, 15, feed.pollIntervalMinutes),
        bindOptionalText(statement, 16, feed.etag),
        bindOptionalText(statement, 17, feed.lastModified),
        feed.lastFetchAt == 0 ? statement.bindNull(18) : statement.bind(18, feed.lastFetchAt),
        feed.lastSuccessAt == 0 ? statement.bindNull(19) : statement.bind(19, feed.lastSuccessAt),
        statement.bind(20, feed.nextFetchAt),
        statement.bind(21, feed.errorCount),
        bindOptionalText(statement, 22, feed.lastError),
        statement.bind(23, feed.disabled),
        statement.bind(24, feed.notifyNew),
        bindOptionalInt(statement, 25, feed.retentionOverride),
        statement.bind(26, feed.position),
        statement.bind(27, feed.updatedAt),
        statement.bind(28, feed.id),
    };
    for (const auto& failure : binds) {
        if (failure.has_value()) {
            return failure;
        }
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> FeedRepository::remove(qint64 feedId) {
    Statement statement(db_, "DELETE FROM feed WHERE id = ?1", "feed delete");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, feedId)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> FeedRepository::get(qint64 feedId, Feed* out, bool* found) {
    Statement statement(db_, QByteArray("SELECT ") + kFeedColumns + " FROM feed WHERE id = ?1",
                        "feed get");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, feedId)) {
        return failure;
    }
    bool row = false;
    if (auto failure = statement.step(&row)) {
        return failure;
    }
    *found = row;
    if (row) {
        readFeed(statement, out);
    }
    return std::nullopt;
}

std::optional<StorageError> FeedRepository::byUrlKey(const QString& urlKey, Feed* out,
                                                     bool* found) {
    Statement statement(db_,
                        QByteArray("SELECT ") + kFeedColumns + " FROM feed WHERE url_key = ?1",
                        "feed by url_key");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, urlKey)) {
        return failure;
    }
    bool row = false;
    if (auto failure = statement.step(&row)) {
        return failure;
    }
    *found = row;
    if (row) {
        readFeed(statement, out);
    }
    return std::nullopt;
}

std::optional<StorageError> FeedRepository::list(QVector<Feed>* out) {
    // Sidebar order: folder tree first, then the user's position, then display title. The folder
    // join is a left join because a feed without a folder has to stay listed.
    Statement statement(
            db_,
            QByteArray("SELECT ") + kFeedColumns
                    + " FROM feed f ORDER BY f.folder_id IS NOT NULL, "
                      "COALESCE(f.folder_id, 0), f.position, f.title COLLATE NOCASE, f.id",
            "feed list");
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
        Feed feed;
        readFeed(statement, &feed);
        out->append(feed);
    }
    return std::nullopt;
}

std::optional<StorageError> FeedRepository::retentionLimits(QVector<FeedRetentionLimit>* out) {
    // The override column only; the default lives in the setting table and the caller resolves
    // it, so retention never reads two sources of truth for one limit.
    Statement statement(db_, "SELECT id, retention_override FROM feed ORDER BY id",
                        "feed retention limits");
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
        FeedRetentionLimit limit;
        limit.feedId = statement.integer64(0);
        limit.limit = statement.isNull(1) ? std::nullopt
                                          : std::optional<int>(statement.integer(1));
        out->append(limit);
    }
    return std::nullopt;
}

std::optional<StorageError> FeedRepository::recordFetch(qint64 feedId,
                                                        const FeedMetadata& metadata) {
    // The UPDATE set is a closed list: custom_title, folder_id, disabled, notify_new,
    // retention_override and position are user state, not fetch state.
    Statement statement(
            db_,
            "UPDATE feed SET etag = ?1, last_modified = ?2, last_fetch_at = ?3, "
            "last_success_at = ?4, next_fetch_at = ?5, error_count = 0, last_error = NULL, "
            "title = COALESCE(NULLIF(?6, ''), title), "
            "site_url = COALESCE(NULLIF(?7, ''), site_url), "
            "description = COALESCE(NULLIF(?9, ''), description), "
            "icon_url = COALESCE(NULLIF(?10, ''), icon_url), ttl_minutes = ?11, updated_at = ?3 "
            "WHERE id = ?8",
            "feed record fetch");
    if (auto failure = statement.failure()) {
        return failure;
    }
    const std::array<std::optional<StorageError>, 11> binds{
        bindOptionalText(statement, 1, metadata.etag),
        bindOptionalText(statement, 2, metadata.lastModified),
        statement.bind(3, metadata.fetchedAt),
        statement.bind(4, metadata.fetchedAt),
        statement.bind(5, metadata.nextFetchAt),
        statement.bind(6, metadata.title),
        statement.bind(7, metadata.siteUrl),
        statement.bind(8, feedId),
        statement.bind(9, metadata.description),
        statement.bind(10, metadata.iconUrl),
        bindOptionalInt(statement, 11, metadata.ttlMinutes),
    };
    for (const auto& failure : binds) {
        if (failure.has_value()) {
            return failure;
        }
    }
    bool row = false;
    if (auto failure = statement.step(&row)) return failure;
    // A redirect that still collides is recorded again right after this.
    return forgetRedirectConflict(db_, feedId);
}

namespace {

// Retry-After and the longest interval are both capped at a day; the slack covers jitter.
constexpr qint64 kFurthestDueSeconds = 26 * 3600;
constexpr int kClientErrorStrikes = 3;

}  // namespace

std::optional<StorageError> FeedRepository::due(qint64 now, int limit, QVector<Feed>* out) {
    Statement statement(db_,
                        QByteArray("SELECT ") + kFeedColumns
                                + " FROM feed WHERE disabled = 0 "
                                  "AND (next_fetch_at <= ?1 OR next_fetch_at > ?2) "
                                  "ORDER BY next_fetch_at ASC LIMIT ?3",
                        "feed due");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bindAll({now, now + kFurthestDueSeconds, limit})) return failure;
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        Feed feed;
        readFeed(statement, &feed);
        out->append(feed);
    }
}

std::optional<StorageError> FeedRepository::markAllDue(qint64 now) {
    Statement statement(db_, "UPDATE feed SET next_fetch_at = ?1 WHERE disabled = 0",
                        "feed mark all due");
    return runOnce(statement, {now});
}

std::optional<StorageError> FeedRepository::recordNotModified(qint64 feedId, qint64 startedAt,
                                                              qint64 finishedAt,
                                                              qint64 nextFetchAt) {
    Transaction transaction(db_, "feed not modified");
    if (auto failure = transaction.failure()) return failure;
    Statement statement(db_,
                        "UPDATE feed SET last_fetch_at = ?1, last_success_at = ?1, "
                        "next_fetch_at = ?2, error_count = 0, last_error = NULL WHERE id = ?3",
                        "feed not modified");
    if (auto failure = runOnce(statement, {finishedAt, nextFetchAt, feedId})) return failure;
    if (changesOnConnection(db_) == 0) return std::nullopt;  // Unsubscribed meanwhile.

    FetchLogEntry entry;
    entry.feedId = feedId;
    entry.startedAt = startedAt;
    entry.finishedAt = finishedAt;
    entry.httpStatus = 304;
    entry.byteCount = 0;
    qint64 logId = 0;
    FetchLogRepository log(db_);
    if (auto failure = log.insert(entry, &logId)) return failure;
    return transaction.commit();
}

std::optional<StorageError> FeedRepository::recordFailure(qint64 feedId, const FeedFailure& failed,
                                                          bool* disabled) {
    *disabled = false;
    Transaction transaction(db_, "feed failure");
    if (auto failure = transaction.failure()) return failure;
    Statement statement(db_,
                        "UPDATE feed SET last_fetch_at = ?1, next_fetch_at = ?2, "
                        "error_count = error_count + ?3, last_error = ?4, updated_at = ?1 "
                        "WHERE id = ?5",
                        "feed failure");
    if (auto failure = runOnce(statement, {failed.finishedAt, failed.nextFetchAt,
                                           failed.countsAsStrike ? 1 : 0, failed.error, feedId})) {
        return failure;
    }
    if (changesOnConnection(db_) == 0) return std::nullopt;  // Unsubscribed meanwhile.

    FetchLogEntry entry;
    entry.feedId = feedId;
    entry.startedAt = failed.startedAt;
    entry.finishedAt = failed.finishedAt;
    entry.httpStatus = failed.httpStatus;
    entry.byteCount = failed.byteCount;
    entry.error = failed.error;
    qint64 logId = 0;
    FetchLogRepository log(db_);
    if (auto failure = log.insert(entry, &logId)) return failure;

    bool turnOff = failed.disableNow;
    if (!turnOff && failed.isClientError) {
        // error_count also counts outages. Two timeouts followed by one 404 must not look like
        // three refusals, so the last attempts themselves are checked.
        Feed feed;
        bool found = false;
        if (auto failure = get(feedId, &feed, &found)) return failure;
        QVector<FetchLogRow> recent;
        if (auto failure = log.recent(feedId, kClientErrorStrikes, &recent)) return failure;
        turnOff = found && feed.errorCount >= kClientErrorStrikes
                  && recent.size() == kClientErrorStrikes;
        for (const FetchLogRow& row : recent) {
            turnOff = turnOff && row.httpStatus >= 400 && row.httpStatus < 500;
        }
    }
    if (turnOff) {
        Statement disable(db_, "UPDATE feed SET disabled = 1 WHERE id = ?1", "feed disable");
        if (auto failure = runOnce(disable, {feedId})) return failure;
    }
    if (auto failure = transaction.commit()) return failure;
    *disabled = turnOff;
    return std::nullopt;
}

std::optional<StorageError> FeedRepository::applyPermanentRedirect(qint64 feedId,
                                                                   const QString& url,
                                                                   const QString& urlKey,
                                                                   qint64 now,
                                                                   qint64* conflictId) {
    *conflictId = 0;
    Feed owner;
    bool found = false;
    if (auto failure = byUrlKey(urlKey, &owner, &found)) return failure;
    if (found && owner.id != feedId) {
        *conflictId = owner.id;
        Statement record(db_,
                         "INSERT OR REPLACE INTO feed_redirect_conflict "
                         "(feed_id, existing_feed_id, detected_at) "
                         "SELECT id, ?2, ?3 FROM feed WHERE id = ?1",
                         "feed redirect conflict record");
        return runOnce(record, {feedId, owner.id, now});
    }
    Statement statement(db_, "UPDATE feed SET url = ?1, url_key = ?2, updated_at = ?3 WHERE id = ?4",
                        "feed permanent redirect");
    if (auto failure = runOnce(statement, {url, urlKey, now, feedId})) return failure;
    return forgetRedirectConflict(db_, feedId);
}

std::optional<StorageError> FeedRepository::redirectConflict(qint64 feedId,
                                                             qint64* existingFeedId) {
    *existingFeedId = 0;
    QVector<qint64> ids;
    if (auto failure = collectIds(
            db_, "SELECT existing_feed_id FROM feed_redirect_conflict WHERE feed_id = ?1",
            {feedId}, &ids)) {
        return failure;
    }
    if (!ids.isEmpty()) *existingFeedId = ids.constFirst();
    return std::nullopt;
}

std::optional<StorageError> FeedRepository::mergeInto(qint64 fromId, qint64 intoId,
                                                      QVector<qint64>* changed,
                                                      QVector<qint64>* removed) {
    tide::Feed from;
    tide::Feed into;
    bool haveFrom = false;
    bool haveInto = false;
    if (auto failure = get(fromId, &from, &haveFrom)) return failure;
    if (auto failure = get(intoId, &into, &haveInto)) return failure;
    if (fromId == intoId || !haveFrom || !haveInto) {
        return StorageError{StorageErrorCode::Statement,
                            QStringLiteral("one of the two feeds no longer exists"),
                            QStringLiteral("feed merge")};
    }

    if (auto failure = collectIds(db_,
                                  "SELECT id FROM article WHERE feed_id = ?1 AND guid IN "
                                  "(SELECT guid FROM article WHERE feed_id = ?2)",
                                  {fromId, intoId}, removed)) {
        return failure;
    }
    // Both the posts that move and the copies that take over state look different afterwards.
    if (auto failure = collectIds(db_,
                                  "SELECT id FROM article WHERE feed_id = ?1 AND guid NOT IN "
                                  "(SELECT guid FROM article WHERE feed_id = ?2) "
                                  "UNION ALL "
                                  "SELECT id FROM article WHERE feed_id = ?2 AND guid IN "
                                  "(SELECT guid FROM article WHERE feed_id = ?1)",
                                  {fromId, intoId}, changed)) {
        return failure;
    }

    static constexpr const char* kSteps[] = {
        "UPDATE article SET is_starred = 1 WHERE feed_id = ?2 AND is_starred = 0 AND guid IN "
        "(SELECT guid FROM article WHERE feed_id = ?1 AND is_starred = 1)",
        "UPDATE article SET is_read = 1, read_at = (SELECT o.read_at FROM article o "
        "WHERE o.feed_id = ?1 AND o.guid = article.guid) WHERE feed_id = ?2 AND is_read = 0 "
        "AND guid IN (SELECT guid FROM article WHERE feed_id = ?1 AND is_read = 1)",
        "UPDATE article SET note = (SELECT o.note FROM article o WHERE o.feed_id = ?1 "
        "AND o.guid = article.guid) WHERE feed_id = ?2 AND coalesce(note, '') = '' AND guid IN "
        "(SELECT guid FROM article WHERE feed_id = ?1 AND coalesce(note, '') <> '')",
        "INSERT OR IGNORE INTO article_tag (article_id, tag_id) SELECT b.id, t.tag_id "
        "FROM article a JOIN article_tag t ON t.article_id = a.id "
        "JOIN article b ON b.feed_id = ?2 AND b.guid = a.guid WHERE a.feed_id = ?1",
        "UPDATE article SET feed_id = ?2 WHERE feed_id = ?1 AND guid NOT IN "
        "(SELECT guid FROM article WHERE feed_id = ?2)",
        "INSERT OR IGNORE INTO feed_tag (feed_id, tag_id) "
        "SELECT ?2, tag_id FROM feed_tag WHERE feed_id = ?1",
        "UPDATE rule SET scope_feed_id = ?2 WHERE scope_feed_id = ?1",
    };
    for (const char* sql : kSteps) {
        Statement statement(db_, sql, "feed merge");
        if (auto failure = runOnce(statement, {fromId, intoId})) return failure;
    }
    return remove(fromId);
}

std::optional<StorageError> FeedRepository::resetForManualRefresh(qint64 feedId, qint64 now) {
    Statement statement(db_,
                        "UPDATE feed SET disabled = 0, error_count = 0, last_error = NULL, "
                        "etag = NULL, last_modified = NULL, next_fetch_at = ?1 WHERE id = ?2",
                        "feed manual refresh");
    return runOnce(statement, {now, feedId});
}

std::optional<StorageError> FeedRepository::recordIcon(qint64 feedId, const QByteArray& icon,
                                                       const QString& etag, qint64 checkedAt) {
    if (icon.isEmpty()) {
        Statement statement(db_, "UPDATE feed SET icon_fetched_at = ?1 WHERE id = ?2",
                            "feed icon checked");
        return runOnce(statement, {checkedAt, feedId});
    }
    Statement statement(db_,
                        "UPDATE feed SET icon_fetched_at = ?1, icon_blob = ?2, "
                        "icon_etag = NULLIF(?3, '') WHERE id = ?4",
                        "feed icon stored");
    return runOnce(statement, {checkedAt, icon, etag, feedId});
}

}  // namespace tide::storage
