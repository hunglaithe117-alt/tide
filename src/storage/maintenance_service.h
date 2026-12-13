// Nightly maintenance: the fixed 02 §6.3 order and the 02 §6.2 fetch_log schedule (T1.6).
//
// D-008 fixes the order — article_fts integrity-check (rebuild on failure) → incremental_vacuum
// → optimize → bounded backup → rotation — because a backup holds a read transaction for its
// whole duration, which would make the vacuum and the shutdown checkpoint no-ops. The order is
// the invariant; running runOnce() twice is safe and is asserted by the tests.
//
// The FTS check is an INSERT into the FTS5 index, so it needs the storage connection; the whole
// sequence runs as one Background command, except the backup, which re-posts its own ticks and
// calls back when it finishes.
#pragma once

#include <QFuture>
#include <QString>
#include <QVector>

#include <atomic>
#include <chrono>

#include "storage/backup_service.h"
#include "storage/storage_engine.h"

namespace tide::storage {

// 02 §6.2 — prune when a day has passed since the last prune, or after 100 fetches, whichever
// comes first. The counters are process state: a restart legitimately prunes once more, because
// "at most once per day" is about not running the DELETE on every fetch.
class FetchLogPruneSchedule {
public:
    static constexpr int kFetchThreshold = 100;
    static constexpr qint64 kIntervalSeconds = 24 * 60 * 60;

    void noteFetch() noexcept;
    bool due(qint64 nowEpoch) const noexcept;
    void recordPrune(qint64 nowEpoch) noexcept;

    int fetchesSincePrune() const noexcept;

private:
    std::atomic<int> fetchesSincePrune_{0};
    std::atomic<qint64> lastPruneEpoch_{0};
};

struct MaintenanceOptions {
    qint64 nowEpoch = 0;                  // 0 => the clock at runOnce() time.
    bool forceFetchLogPrune = false;      // "prune now", e.g. the diagnostics dialog.
    int fetchLogKeepPerFeed = 50;         // 02 §6.2.
    qint64 fetchLogCutoffEpoch = 0;       // 0 => now - 30 days.
    bool runBackup = true;
};

struct MaintenanceReport {
    bool ftsOk = true;
    bool ftsRebuilt = false;
    QString ftsError;

    bool vacuumOk = false;
    bool optimizeOk = false;
    QString maintenanceError;

    bool fetchLogPruned = false;
    bool fetchLogOk = true;
    int fetchLogDeleted = 0;
    QString fetchLogError;

    bool backupAttempted = false;
    bool backupOk = false;
    QString backupPath;
    QString backupError;

    bool ok() const noexcept;
};

class MaintenanceService {
public:
    // `engine` must be started and outlive the service and every future it hands out.
    //
    // Destruction contract: runOnce() queues a Background command that uses this object's backup
    // service and prune schedule, so ~MaintenanceService waits for every run it started before
    // those members are destroyed. It is therefore safe to destroy the service immediately after
    // runOnce() returns, but only on a thread that is not the storage thread — destroying it from
    // inside a storage command would wait on the very run that cannot make progress.
    explicit MaintenanceService(StorageEngine& engine, BackupOptions backupOptions = {});
    ~MaintenanceService();

    MaintenanceService(const MaintenanceService&) = delete;
    MaintenanceService& operator=(const MaintenanceService&) = delete;

    // Called after every completed fetch; drives the "or every 100 fetches" half of 02 §6.2.
    // Safe from any thread.
    void noteFetchCompleted();

    // One maintenance pass. The returned future completes when the backup (if any) has finished,
    // because rotation is the last step of the sequence.
    QFuture<MaintenanceReport> runOnce(MaintenanceOptions options = {});

    FetchLogPruneSchedule& fetchLogSchedule() noexcept { return fetchLogSchedule_; }

private:
    StorageEngine& engine_;
    BackupService backup_;
    FetchLogPruneSchedule fetchLogSchedule_;
    // Every run started by runOnce(): the destructor waits on them before the members above die.
    QVector<QFuture<MaintenanceReport>> runs_;
};

}  // namespace tide::storage
