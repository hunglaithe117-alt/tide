#include "storage/repositories/fetch_log_repository.h"

#include <array>

#include "storage/repositories/statement.h"

namespace tide::storage {

FetchLogRepository::FetchLogRepository(Database& db) : db_(db) {}

std::optional<StorageError> FetchLogRepository::insert(const FetchLogEntry& entry, qint64* id) {
    Statement statement(
            db_,
            "INSERT INTO fetch_log (feed_id, started_at, finished_at, http_status, bytes, "
            "item_count, error) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)",
            "fetch_log insert");
    if (auto failure = statement.failure()) {
        return failure;
    }
    const std::array<std::optional<StorageError>, 7> binds{
        statement.bind(1, entry.feedId),
        statement.bind(2, entry.startedAt),
        entry.finishedAt == 0 ? statement.bindNull(3) : statement.bind(3, entry.finishedAt),
        entry.httpStatus == 0 ? statement.bindNull(4) : statement.bind(4, entry.httpStatus),
        entry.byteCount < 0 ? statement.bindNull(5) : statement.bind(5, entry.byteCount),
        statement.bind(6, entry.itemCount),
        entry.error.isEmpty() ? statement.bindNull(7) : statement.bind(7, entry.error),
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

std::optional<StorageError> FetchLogRepository::recent(qint64 feedId, int limit,
                                                       QVector<FetchLogRow>* out) {
    Statement statement(db_,
                        "SELECT id, started_at, finished_at, http_status, bytes, item_count, error "
                        "FROM fetch_log WHERE feed_id = ?1 "
                        "ORDER BY started_at DESC, id DESC LIMIT ?2",
                        "fetch_log recent");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, feedId)) {
        return failure;
    }
    if (auto failure = statement.bind(2, limit)) {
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
        FetchLogRow entry;
        entry.id = statement.integer64(0);
        entry.startedAt = statement.integer64(1);
        entry.finishedAt = statement.integer64(2);
        entry.httpStatus = statement.integer(3);
        entry.byteCount = statement.isNull(4) ? -1 : statement.integer64(4);
        entry.itemCount = statement.integer(5);
        entry.error = statement.text(6);
        out->append(entry);
    }
    return std::nullopt;
}

std::optional<StorageError> FetchLogRepository::prune(qint64 cutoffEpoch, int keepPerFeed,
                                                      int* deleted) {
    // 02 §6.2 in one statement: the age bound and the per-feed newest-N bound are independent
    // reasons to delete, so a row survives only when it satisfies neither. The subquery walks
    // idx_fetch_log_feed_time, which is (feed_id, started_at DESC).
    Statement statement(db_,
                        "DELETE FROM fetch_log "
                        "WHERE started_at < ?1 "
                        "   OR id NOT IN (SELECT newer.id FROM fetch_log newer "
                        "                  WHERE newer.feed_id = fetch_log.feed_id "
                        "                  ORDER BY newer.started_at DESC, newer.id DESC "
                        "                  LIMIT ?2)",
                        "fetch_log prune");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, cutoffEpoch)) {
        return failure;
    }
    if (auto failure = statement.bind(2, keepPerFeed)) {
        return failure;
    }
    bool row = false;
    if (auto failure = statement.step(&row)) {
        return failure;
    }
    *deleted = changesOnConnection(db_);
    return std::nullopt;
}

}  // namespace tide::storage
