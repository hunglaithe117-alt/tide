// The `outbox` table: messages waiting to be sent to the user's integrations.
//
// A row holds the content and the id of its target. The destination and every credential stay in
// the Keychain.
#pragma once

#include <QString>
#include <QVector>

#include <optional>

#include "storage/database.h"

namespace tide::storage {

struct OutboxRow {
    qint64 id = 0;
    QString kind;  // "slack", "discord", "teams", "webhook", "telegram" or "email".
    QString targetKey;
    QString payloadJson;
    bool dead = false;  // Out of attempts; waits for the user.
    qint64 createdAt = 0;
    int attempts = 0;
    int maxAttempts = 4;  // The first try plus one after each backoff step.
    qint64 nextAttemptAt = 0;
    QString lastError;
};

class OutboxRepository {
public:
    explicit OutboxRepository(Database& db);

    // Uses kind, targetKey, payloadJson, createdAt, maxAttempts and nextAttemptAt.
    std::optional<StorageError> insert(const OutboxRow& row, qint64* id);

    // Pending rows due at `now`, longest due first.
    std::optional<StorageError> due(qint64 now, int limit, QVector<OutboxRow>* out);

    // Null when nothing is pending.
    std::optional<StorageError> nextDueAt(std::optional<qint64>* out);

    // `row.id` keeps the content and takes the row's attempts, dead, nextAttemptAt and lastError.
    std::optional<StorageError> recordFailure(const OutboxRow& row);

    std::optional<StorageError> remove(qint64 id);

    // Newest first.
    std::optional<StorageError> deadLetters(QVector<OutboxRow>* out);

    // Gives a dead row a fresh set of attempts, starting now. Id 0 means every dead row.
    std::optional<StorageError> retryDead(qint64 id, qint64 now);
    std::optional<StorageError> discardDead(qint64 id);

    // Removes everything addressed to a deleted target.
    std::optional<StorageError> removeForTarget(const QString& targetKey);

private:
    Database& db_;
};

}  // namespace tide::storage
