// The `fetch_log` table: one row per fetch attempt, pruned to 50 rows per feed or 30 days
// (02 §5.4 step 5, §6.2).
#pragma once

#include <QString>
#include <QVector>

#include <optional>

#include "storage/database.h"

namespace tide::storage {

// What one fetch attempt recorded. `httpStatus` 0 and `byteCount` -1 mean "unknown" and are
// stored as NULL, which is what the diagnostics dialog (05 §7.1) renders as a dash.
struct FetchLogEntry {
    qint64 feedId = 0;
    qint64 startedAt = 0;
    qint64 finishedAt = 0;
    int httpStatus = 0;
    qint64 byteCount = -1;
    int itemCount = 0;
    QString error;
};

struct FetchLogRow {
    qint64 id = 0;
    qint64 startedAt = 0;
    qint64 finishedAt = 0;
    int httpStatus = 0;
    qint64 byteCount = -1;
    int itemCount = 0;
    QString error;
};

class FetchLogRepository {
public:
    explicit FetchLogRepository(Database& db);

    std::optional<StorageError> insert(const FetchLogEntry& entry, qint64* id);

    // Newest first; `limit` bounds the diagnostics dialog's list.
    std::optional<StorageError> recent(qint64 feedId, int limit, QVector<FetchLogRow>* out);

    // 02 §6.2 — deletes rows older than `cutoff` and everything beyond the newest `keepPerFeed`
    // rows of each feed. `deleted` receives the number of rows removed.
    std::optional<StorageError> prune(qint64 cutoffEpoch, int keepPerFeed, int* deleted);

private:
    Database& db_;
};

}  // namespace tide::storage
