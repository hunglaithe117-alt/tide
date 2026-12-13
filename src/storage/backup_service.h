// Bounded, single-source online backup (02 §6.3, D-008).
//
// sqlite3_backup_step copies pages from the live connection into a destination snapshot; the
// source keeps its read transaction open between steps, so the backup is chunked (256 pages per
// Background tick by default), has a hard wall-clock cap, and is aborted by the cancel hook the
// engine runs before wal_checkpoint(TRUNCATE) at shutdown (02 §4.1). A backup that would not fit
// is refused before the temporary file is created: the reservation uses the database's own
// `page_count * page_size`, not the file size, because the file size ignores the `-wal` and the
// retained snapshots are peak usage (D-014 correction 2).
//
// All sqlite3 handles live in storage-thread state. The public methods are callable from the
// owning thread; the posted ticks and the cancel hook run on the storage thread.
//
// Signals are posted to the owning thread, never emitted from the storage thread. An auto-retry
// tick that outlives this object is harmless: it carries the shared state, not the service, so it
// resolves its own attempt and schedules no further one.
#pragma once

#include <QFuture>
#include <QObject>
#include <QString>

#include <chrono>
#include <functional>
#include <memory>

#include "storage/storage_engine.h"

namespace tide::storage {

// D-014 — `keep + 1` snapshots are the peak: the one being written plus the retained ones.
inline constexpr int kBackupKeep = 3;
inline constexpr qint64 kBackupReserveBytes = 256LL * 1024 * 1024;
inline constexpr int kBackupPagesPerStep = 256;
inline constexpr std::chrono::seconds kBackupWallClockCap{120};

struct BackupOptions {
    // Empty means `<database directory>/backups`.
    QString directory;
    int keep = kBackupKeep;
    int pagesPerStep = kBackupPagesPerStep;
    std::chrono::milliseconds interStepDelay{0};
    std::chrono::milliseconds maxDuration{kBackupWallClockCap};
    qint64 reserveBytes = kBackupReserveBytes;
    // A cap/capacity failure retries at the next idle window (02 §6.3); a test that exercises
    // the failure path turns this off so it can inspect the directory.
    bool autoRetry = true;
    std::chrono::milliseconds retryDelay{30000};
};

struct BackupResult {
    bool ok = false;
    QString path;
    QString reason;
    qint64 bytes = 0;
};

// Defined in backup_service.cpp: the sqlite3 handles are storage-thread state and never appear
// in this header, which keeps <sqlite3.h> out of every consumer.
struct BackupSharedState;

class BackupService : public QObject {
    Q_OBJECT

public:
    // Registers the pre-checkpoint cancel hook. `engine` must outlive the service; the service
    // must not be destroyed while a backup is in flight unless the engine is closed first or
    // afterwards (the hook still finishes the handle, but no signal can be delivered to a dead
    // receiver).
    explicit BackupService(StorageEngine& engine, BackupOptions options = {},
                           QObject* parent = nullptr);
    ~BackupService() override;

    BackupService(const BackupService&) = delete;
    BackupService& operator=(const BackupService&) = delete;

    // Begins an attempt, or joins the one in flight. `stamp` names `tide-<stamp>.db`; empty
    // means a UTC timestamp. `onFinished` runs on the storage thread after the attempt's
    // signals, which is how the nightly maintenance sequence waits for its final step.
    QFuture<BackupResult> backupNow(QString stamp = QString(),
                                    std::function<void(const BackupResult&)> onFinished = {});

    bool inFlight() const;
    BackupResult lastResult() const;

signals:
    void backupCompleted(const QString& path);
    void backupFailed(const QString& reason);

private slots:
    // Invoked by name from the storage thread (`QMetaObject::invokeMethod`, queued). The name is
    // the only thing that crosses the thread boundary: the results travel through
    // BackupSharedState::pendingNotifications, read under the state mutex, so no record is ever
    // copied inside a Qt event object whose internals ThreadSanitizer cannot observe.
    void drainNotifications();

private:
    StorageEngine& engine_;
    std::shared_ptr<BackupSharedState> state_;
};

}  // namespace tide::storage
