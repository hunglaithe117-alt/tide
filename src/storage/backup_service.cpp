#include "storage/backup_service.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QMutex>
#include <QPointer>
#include <QPromise>
#include <QStorageInfo>
#include <QVector>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <deque>
#include <chrono>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

#include <spdlog/spdlog.h>

// tide_storage is the only target allowed to include this (01 §2).
#include <sqlite3.h>

#include "storage/repositories/statement.h"

namespace tide::storage {
namespace {

qint64 elapsedMs(std::chrono::steady_clock::time_point start) {
    return static_cast<qint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now() - start)
                                       .count());
}

// fsync/F_FULLFSYNC one path. The rename that publishes the snapshot is only durable once both
// the file and the directory entry that names it are on stable storage (correction 4).
bool fullFsync(const QString& path) {
    const QByteArray nativePath = QFile::encodeName(path);
    const int fd = ::open(nativePath.constData(), O_RDONLY);
    if (fd < 0) {
        return false;
    }
    bool ok = false;
#if defined(Q_OS_MACOS)
    // On APFS only F_FULLFSYNC reaches the media; plain fsync may leave data in the drive cache.
    ok = ::fcntl(fd, F_FULLFSYNC) == 0;
    if (!ok) {
        ok = ::fsync(fd) == 0;
    }
#else
    ok = ::fsync(fd) == 0;
#endif
    ::close(fd);
    return ok;
}

std::optional<StorageError> readPragmaInt64(Database& db, const char* pragma, qint64* value) {
    Statement statement(db, pragma, "backup capacity");
    if (auto failure = statement.failure()) {
        return failure;
    }
    bool row = false;
    if (auto failure = statement.step(&row)) {
        return failure;
    }
    if (!row) {
        return StorageError{StorageErrorCode::Pragma,
                            QStringLiteral("%1 returned no row").arg(QString::fromLatin1(pragma)),
                            QStringLiteral("backup capacity")};
    }
    *value = statement.integer64(0);
    return std::nullopt;
}

// Newest first by name: the stamp sorts chronologically, so name order is age order.
void pruneSnapshots(const QString& directory, int keep) {
    QDir dir(directory);
    const QStringList names = dir.entryList({QStringLiteral("tide-*.db")}, QDir::Files,
                                           QDir::Name | QDir::Reversed);
    const qsizetype firstRemoved = std::max<qsizetype>(0, static_cast<qsizetype>(keep));
    for (qsizetype index = firstRemoved; index < names.size(); ++index) {
        const QString path = dir.filePath(names.at(index));
        if (!QFile::remove(path)) {
            spdlog::warn("backup rotation could not remove {}", path.toStdString());
        }
    }
}

}  // namespace

struct BackupSharedState {
    mutable std::mutex mutex;
    bool inFlight = false;
    std::unique_ptr<QPromise<BackupResult>> promise;
    QFuture<BackupResult> future;
    BackupResult lastResult;
    QVector<std::function<void(const BackupResult&)>> callbacks;
    // Raw, not QPointer: only ever read and written under `mutex` above, and QPointer's
    // non-atomic weak reference would itself be a cross-thread write on the storage thread.
    BackupService* owner = nullptr;
    // Results waiting for the owner's thread. Guarded by `mutex`; the queued call carries no
    // payload, so every byte of BackupResult is published through a lock both threads take.
    std::deque<BackupResult> pendingNotifications;
    bool drainQueued = false;
    StorageEngine* engine = nullptr;
    BackupOptions options;
    QString stamp;
    std::chrono::steady_clock::time_point startedAt;

    // Storage-thread only: the destination connection and the backup handle it drives.
    sqlite3* destination = nullptr;
    sqlite3_backup* handle = nullptr;
    QString tmpPath;
    QString finalPath;
};

namespace {

using State = BackupSharedState;

void releaseResources(State& state, bool removeTemporary) {
    if (state.handle != nullptr) {
        // sqlite3_backup_finish is required even after SQLITE_DONE: it releases the source's
        // read transaction, which is what lets wal_checkpoint(TRUNCATE) drain at shutdown.
        sqlite3_backup_finish(state.handle);
        state.handle = nullptr;
    }
    if (state.destination != nullptr) {
        sqlite3_close_v2(state.destination);
        state.destination = nullptr;
    }
    if (removeTemporary && !state.tmpPath.isEmpty()) {
        QFile::remove(state.tmpPath);
    }
    state.tmpPath.clear();
    state.finalPath.clear();
}

void finishAttempt(const std::shared_ptr<State>& state, const BackupResult& result, bool retry);

// Starts one attempt from the shared state alone. backupNow() and the auto-retry tick both call
// it, which is what keeps a retry independent of the BackupService object: a posted retry that
// runs after the service is destroyed still has the state it needs and nothing dangling.
QFuture<BackupResult> startFromState(const std::shared_ptr<State>& state, QString stamp,
                                     std::function<void(const BackupResult&)> onFinished);

void failAttempt(const std::shared_ptr<State>& state, const QString& reason, bool retry) {
    BackupResult result;
    result.ok = false;
    result.reason = reason;
    finishAttempt(state, result, retry);
}

QString beginAttempt(const std::shared_ptr<State>& state, StorageContext& context) {
    const BackupOptions& options = state->options;

    QString directory = options.directory;
    if (directory.isEmpty()) {
        directory = QFileInfo(context.db.path()).absolutePath() + QStringLiteral("/backups");
    }
    if (!QDir().mkpath(directory)) {
        return QStringLiteral("cannot create the backup directory '%1'").arg(directory);
    }

    // D-014 correction 2 — size from the database's own page accounting, never the file size:
    // page_count * page_size includes what the `-wal` would be merged into a checkpoint.
    qint64 pageCount = 0;
    qint64 pageSize = 0;
    if (auto failure = readPragmaInt64(context.db, "PRAGMA page_count;", &pageCount)) {
        return failure->message;
    }
    if (auto failure = readPragmaInt64(context.db, "PRAGMA page_size;", &pageSize)) {
        return failure->message;
    }
    const qint64 databaseSize = pageCount * pageSize;
    const qint64 required = static_cast<qint64>(std::max(1, options.keep) + 1) * databaseSize +
                            options.reserveBytes;
    const QStorageInfo storage(directory);
    if (!storage.isValid() ||
        storage.bytesAvailable() < required) {
        return QStringLiteral("not enough disk space for the snapshot: %1 bytes available, "
                              "%2 required (keep %3, database %4 bytes)")
                .arg(storage.isValid() ? storage.bytesAvailable() : 0)
                .arg(required)
                .arg(options.keep)
                .arg(databaseSize);
    }

    QString stamp = state->stamp;
    if (stamp.isEmpty()) {
        stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
    }
    const QDir dir(directory);
    state->tmpPath = dir.filePath(QStringLiteral("tide-%1.db.tmp").arg(stamp));
    state->finalPath = dir.filePath(QStringLiteral("tide-%1.db").arg(stamp));
    QFile::remove(state->tmpPath);

    sqlite3* destination = nullptr;
    const QByteArray tmpPath = state->tmpPath.toUtf8();
    const int rc = sqlite3_open_v2(tmpPath.constData(), &destination,
                                   SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                                           SQLITE_OPEN_NOMUTEX,
                                   nullptr);
    if (rc != SQLITE_OK) {
        const QString detail = destination != nullptr
                                       ? QString::fromUtf8(sqlite3_errmsg(destination))
                                       : QStringLiteral("code %1").arg(rc);
        if (destination != nullptr) {
            sqlite3_close_v2(destination);
        }
        QFile::remove(state->tmpPath);
        return QStringLiteral("cannot open the snapshot '%1': %2").arg(state->tmpPath, detail);
    }
    state->destination = destination;

    state->handle = sqlite3_backup_init(destination, "main", context.db.handle(), "main");
    if (state->handle == nullptr) {
        return QStringLiteral("sqlite3_backup_init failed: %1")
                .arg(QString::fromUtf8(sqlite3_errmsg(destination)));
    }
    return {};
}

void pruneSnapshotsFor(const State& state) {
    pruneSnapshots(QFileInfo(state.finalPath).absolutePath(), state.options.keep);
}

void completeAttempt(const std::shared_ptr<State>& state) {
    const QString tmpPath = state->tmpPath;
    const QString finalPath = state->finalPath;
    if (state->handle != nullptr) {
        const int rc = sqlite3_backup_finish(state->handle);
        state->handle = nullptr;
        if (rc != SQLITE_OK) {
            failAttempt(state,
                        QStringLiteral("sqlite3_backup_finish failed with code %1").arg(rc), true);
            return;
        }
    }
    if (state->destination != nullptr) {
        sqlite3_close_v2(state->destination);
        state->destination = nullptr;
    }
    if (!fullFsync(tmpPath)) {
        failAttempt(state, QStringLiteral("fsync of the snapshot '%1' failed").arg(tmpPath), true);
        return;
    }
    // 02 §6.3 — the snapshot is published with one atomic replace. QFile::rename refuses an
    // existing destination, and removing it first would delete the last good snapshot if the
    // second step ever failed; rename(2) replaces it in a single directory operation, which the
    // directory fsync below then makes durable.
    const QByteArray source = QFile::encodeName(tmpPath);
    const QByteArray destination = QFile::encodeName(finalPath);
    if (::rename(source.constData(), destination.constData()) != 0) {
        failAttempt(state,
                    QStringLiteral("cannot publish the snapshot '%1': %2")
                            .arg(finalPath, QString::fromLocal8Bit(std::strerror(errno))),
                    true);
        return;
    }
    if (!fullFsync(finalPath)) {
        spdlog::warn("backup fsync after rename failed for {}", finalPath.toStdString());
    }
    if (!fullFsync(QFileInfo(finalPath).absolutePath())) {
        spdlog::warn("backup directory fsync failed for {}",
                     QFileInfo(finalPath).absolutePath().toStdString());
    }
    pruneSnapshotsFor(*state);

    BackupResult result;
    result.ok = true;
    result.path = finalPath;
    result.bytes = QFileInfo(finalPath).size();
    finishAttempt(state, result, false);
}

void finishAttempt(const std::shared_ptr<State>& state, const BackupResult& result, bool retry) {
    QVector<std::function<void(const BackupResult&)>> callbacks;
    std::unique_ptr<QPromise<BackupResult>> promise;
    bool retryDue = false;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        // The attempt check comes first and the handles are released inside the lock: the cancel
        // hook runs finishAttempt() on the storage thread while a caller whose post was refused
        // (engine closing) runs it on its own thread, and both would otherwise finish the same
        // backup handle and the same temporary file.
        if (!state->inFlight) {
            return;
        }
        state->inFlight = false;
        // Released before the future is completed, so the source's read transaction is gone by
        // the time the caller sees the result.
        releaseResources(*state, !result.ok);
        state->lastResult = result;
        promise = std::move(state->promise);
        callbacks = std::exchange(state->callbacks, {});
        // A retry is armed only while an owner exists. A retry that was already posted still runs
        // safely (it captures the state alone); it just must not start a fresh attempt chain whose
        // notification nobody can receive.
        retryDue = retry && state->options.autoRetry && state->owner != nullptr;

        // The signal is posted rather than emitted: the service lives on the caller's thread.
        // Only the method name crosses the boundary; the result waits in pendingNotifications and
        // drainNotifications() reads it under this same mutex. Holding the lock across the check
        // and the post is what makes the post safe — ~BackupService takes it to clear the owner,
        // so the receiver cannot be destroyed between the check and the post, and a call still
        // queued when the object dies is discarded with it.
        if (state->owner != nullptr) {
            state->pendingNotifications.push_back(result);
            if (!state->drainQueued) {
                state->drainQueued = true;
                QMetaObject::invokeMethod(state->owner, "drainNotifications", Qt::QueuedConnection);
            }
        }
    }

    // Completed outside the lock: a QtFuture::Launch::Sync continuation runs inside finish() and
    // may call inFlight()/lastResult(), which take the same mutex.
    if (promise) {
        promise->addResult(result);
        promise->finish();
    }

    if (result.ok) {
        spdlog::info("backup completed: {} ({} bytes)", result.path.toStdString(), result.bytes);
    } else {
        spdlog::warn("backup failed: {}", result.reason.toStdString());
    }

    // Callbacks stay on the storage thread. They are in-process continuations (the nightly
    // maintenance sequence's wait for its last step), never a UI receiver, so they need no
    // thread hop and no lifetime guard beyond the state they capture.
    for (const auto& callback : callbacks) {
        callback(result);
    }

    if (retryDue) {
        state->engine->postAfter(
                StoragePriority::Background, state->options.retryDelay,
                [state](StorageContext&) { startFromState(state, QString(), {}); });
    }
}

void runTick(const std::shared_ptr<State>& state, StorageContext& context) {
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (!state->inFlight) {
            return;
        }
    }

    if (state->handle == nullptr) {
        const QString reason = beginAttempt(state, context);
        if (!reason.isEmpty()) {
            failAttempt(state, reason, true);
            return;
        }
    }

    // The cap is checked before the first step and after every tick, so a backup that cannot
    // finish inside the window is abandoned rather than holding the WAL reader open (D-008).
    if (elapsedMs(state->startedAt) >= state->options.maxDuration.count()) {
        failAttempt(state, QStringLiteral("backup exceeded the %1 ms wall-clock cap")
                                    .arg(state->options.maxDuration.count()),
                    true);
        return;
    }

    const int rc = sqlite3_backup_step(state->handle, state->options.pagesPerStep);
    switch (rc) {
        case SQLITE_DONE:
            completeAttempt(state);
            return;
        case SQLITE_OK:
        case SQLITE_BUSY:
        case SQLITE_LOCKED:
            break;
        default:
            failAttempt(state,
                        QStringLiteral("sqlite3_backup_step failed with code %1: %2")
                                .arg(rc)
                                .arg(QString::fromUtf8(sqlite3_errmsg(state->destination))),
                        true);
            return;
    }

    if (elapsedMs(state->startedAt) >= state->options.maxDuration.count()) {
        failAttempt(state, QStringLiteral("backup exceeded the %1 ms wall-clock cap")
                                    .arg(state->options.maxDuration.count()),
                    true);
        return;
    }

    // If the engine has begun closing, the tick it would have run is dropped. Resolve the attempt
    // here rather than leaving inFlight set and the caller's future pending until the cancel hook
    // happens to run.
    if (!state->engine->postAfter(StoragePriority::Background, state->options.interStepDelay,
                                  [state](StorageContext& next) { runTick(state, next); })) {
        failAttempt(state, QStringLiteral("storage engine is not accepting work"), false);
    }
}

QFuture<BackupResult> startFromState(const std::shared_ptr<State>& state, QString stamp,
                                     std::function<void(const BackupResult&)> onFinished) {
    QFuture<BackupResult> future;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (onFinished) {
            state->callbacks.append(std::move(onFinished));
        }
        if (state->inFlight) {
            return state->future;
        }
        auto promise = std::make_unique<QPromise<BackupResult>>();
        promise->start();
        state->future = promise->future();
        state->promise = std::move(promise);
        state->inFlight = true;
        state->stamp = std::move(stamp);
        state->startedAt = std::chrono::steady_clock::now();
        state->lastResult = BackupResult{};
        future = state->future;
    }

    const bool posted = state->engine->postAfter(
            StoragePriority::Background, std::chrono::milliseconds{0},
            [state](StorageContext& context) { runTick(state, context); });
    if (!posted) {
        // Never started, failed to open, or closing: no thread will run the tick, so the attempt
        // completes now instead of leaving the caller waiting on a future nobody will resolve.
        BackupResult result;
        result.reason = QStringLiteral("storage engine is not accepting work");
        finishAttempt(state, result, false);
    }
    return future;
}

void abortAttempt(const std::shared_ptr<State>& state, const QString& reason) {
    failAttempt(state, reason, false);
}

}  // namespace

BackupService::BackupService(StorageEngine& engine, BackupOptions options, QObject* parent)
    : QObject(parent), engine_(engine), state_(std::make_shared<BackupSharedState>()) {
    state_->engine = &engine_;
    state_->options = std::move(options);
    state_->owner = this;
    // 02 §4.1 / D-008 — the hook runs on the storage thread before the queued Background work
    // is dropped and before wal_checkpoint(TRUNCATE). It captures the state, not `this`, so the
    // handle is still finished if the service object is gone by shutdown.
    engine_.addCancelHook(
            [state = state_] { abortAttempt(state, QStringLiteral("canceled before WAL checkpoint")); });
}

BackupService::~BackupService() {
    // The other half of finishAttempt()'s check-and-post: the owner is cleared under the state
    // mutex, so no notification can be posted to a receiver that is already being destroyed.
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->owner = nullptr;
    state_->drainQueued = false;
    state_->pendingNotifications.clear();
}

void BackupService::drainNotifications() {
    std::deque<BackupResult> pending;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        pending.swap(state_->pendingNotifications);
        state_->drainQueued = false;
    }
    // Constructed and checked on this thread only, so the guard costs no cross-thread refcount.
    // A slot connected to the first signal is free to destroy the service; the records behind it
    // then go nowhere instead of through a dangling pointer.
    const QPointer<BackupService> guard(this);
    for (const BackupResult& result : pending) {
        if (guard.isNull()) {
            return;
        }
        if (result.ok) {
            emit backupCompleted(result.path);
        } else {
            emit backupFailed(result.reason);
        }
    }
}

QFuture<BackupResult> BackupService::backupNow(
        QString stamp, std::function<void(const BackupResult&)> onFinished) {
    return startFromState(state_, std::move(stamp), std::move(onFinished));
}

bool BackupService::inFlight() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->inFlight;
}

BackupResult BackupService::lastResult() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->lastResult;
}

}  // namespace tide::storage
