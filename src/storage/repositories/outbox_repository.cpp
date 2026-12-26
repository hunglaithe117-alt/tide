#include "storage/repositories/outbox_repository.h"

#include "storage/repositories/statement.h"

namespace tide::storage {
namespace {

constexpr char kColumns[] =
    "SELECT id, kind, target_key, payload_json, status, created_at, attempts, max_attempts, "
    "next_attempt_at, last_error FROM outbox ";

std::optional<StorageError> run(Database& db, const char* sql, const QVector<QVariant>& binds,
                                const char* context) {
    Statement statement(db, sql, context);
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bindAll(binds)) return failure;
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> readRows(Database& db, const char* tail, const QVector<QVariant>& binds,
                                     QVector<OutboxRow>* out) {
    Statement statement(db, QByteArray(kColumns) + tail, "outbox list");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bindAll(binds)) return failure;
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        OutboxRow item;
        item.id = statement.integer64(0);
        item.kind = statement.text(1);
        item.targetKey = statement.text(2);
        item.payloadJson = statement.text(3);
        item.dead = statement.text(4) == QLatin1String("dead");
        item.createdAt = statement.integer64(5);
        item.attempts = statement.integer(6);
        item.maxAttempts = statement.integer(7);
        item.nextAttemptAt = statement.integer64(8);
        item.lastError = statement.text(9);
        out->append(item);
    }
}

}  // namespace

OutboxRepository::OutboxRepository(Database& db) : db_(db) {}

std::optional<StorageError> OutboxRepository::insert(const OutboxRow& row, qint64* id) {
    if (auto failure =
            run(db_,
                "INSERT INTO outbox (kind, target_key, payload_json, created_at, max_attempts, "
                "next_attempt_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6)",
                {row.kind, row.targetKey, row.payloadJson, row.createdAt, row.maxAttempts,
                 row.nextAttemptAt},
                "outbox insert")) {
        return failure;
    }
    *id = lastInsertRowId(db_);
    return std::nullopt;
}

std::optional<StorageError> OutboxRepository::due(qint64 now, int limit, QVector<OutboxRow>* out) {
    return readRows(db_,
                    "WHERE status = 'pending' AND next_attempt_at <= ?1 "
                    "ORDER BY next_attempt_at, id LIMIT ?2",
                    {now, limit}, out);
}

std::optional<StorageError> OutboxRepository::nextDueAt(std::optional<qint64>* out) {
    Statement statement(db_, "SELECT min(next_attempt_at) FROM outbox WHERE status = 'pending'",
                        "outbox next due");
    if (auto failure = statement.failure()) return failure;
    bool row = false;
    if (auto failure = statement.step(&row)) return failure;
    *out = row && !statement.isNull(0) ? std::optional<qint64>(statement.integer64(0))
                                       : std::nullopt;
    return std::nullopt;
}

std::optional<StorageError> OutboxRepository::recordFailure(const OutboxRow& row) {
    return run(db_,
               "UPDATE outbox SET status = ?1, attempts = ?2, next_attempt_at = ?3, "
               "last_error = ?4 WHERE id = ?5",
               {row.dead ? QStringLiteral("dead") : QStringLiteral("pending"), row.attempts,
                row.nextAttemptAt, row.lastError, row.id},
               "outbox failure");
}

std::optional<StorageError> OutboxRepository::remove(qint64 id) {
    return run(db_, "DELETE FROM outbox WHERE id = ?1", {id}, "outbox delete");
}

std::optional<StorageError> OutboxRepository::deadLetters(QVector<OutboxRow>* out) {
    return readRows(db_, "WHERE status = 'dead' ORDER BY created_at DESC, id DESC", {}, out);
}

std::optional<StorageError> OutboxRepository::retryDead(qint64 id, qint64 now) {
    return run(db_,
               "UPDATE outbox SET status = 'pending', attempts = 0, next_attempt_at = ?2 "
               "WHERE status = 'dead' AND (?1 = 0 OR id = ?1)",
               {id, now}, "outbox retry");
}

std::optional<StorageError> OutboxRepository::discardDead(qint64 id) {
    return run(db_, "DELETE FROM outbox WHERE status = 'dead' AND (?1 = 0 OR id = ?1)", {id},
               "outbox discard");
}

std::optional<StorageError> OutboxRepository::removeForTarget(const QString& targetKey) {
    return run(db_, "DELETE FROM outbox WHERE target_key = ?1", {targetKey},
               "outbox delete target");
}

}  // namespace tide::storage
