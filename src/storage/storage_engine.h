// The submit facade over StorageThread (02 §4.1).
//
// StorageEngine is a plain object owned by the caller's thread. It owns no QObject and no
// connection: submit() moves a callable into the two-lane queue, the command runs on the
// storage thread with the live Database, and the caller receives a QFuture. Continuations
// attached with future.then(receiver, cb) marshal to the receiver's thread and auto-cancel
// when the receiver dies.
//
// Cancellation has exactly one mechanism: a command destroyed before it runs destroys its
// QPromise before finish(), and QPromise's destructor cancels the future. That covers both
// "close() dropped the queued Background lane" and "submit() after close()".
#pragma once

#include <QFuture>
#include <QString>

#include <chrono>
#include <exception>
#include <functional>
#include <vector>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

#include "storage/database.h"
#include "storage/storage_context.h"
#include "storage/storage_priority.h"
#include "storage/storage_signals.h"
#include "storage/storage_thread.h"

namespace tide::storage {
namespace detail {

// The type-erased bridge between submit()'s template and the queue. The promise lives inside
// the command, so nothing outside this class (and StorageEngine::submit) ever names a QPromise
// and destroying the command is the single cancellation path.
template <typename Result, typename Fn>
class SubmittedCommand final : public StorageCommand {
public:
    SubmittedCommand(StoragePriority priority, Fn fn)
        : priority_(priority), fn_(std::move(fn)) {
        promise_.start();
        future_ = promise_.future();
    }

    StoragePriority priority() const noexcept override { return priority_; }

    bool run(StorageContext& context) override {
        try {
            if constexpr (std::is_void_v<Result>) {
                fn_(context);
            } else {
                promise_.addResult(fn_(context));
            }
        } catch (...) {
            // Isolation point: a throwing command must not take the only connection down with
            // it. The exception travels to the caller through the future instead.
            promise_.setException(std::current_exception());
            return false;
        }
        return true;
    }

    // The storage loop calls this after emitDeltas() and the latency sample, so a continuation
    // never reads a model that has not been told about the command's changes (02 §4.1).
    void finish() override { promise_.finish(); }

    QFuture<Result> future() const { return future_; }

private:
    StoragePriority priority_;
    Fn fn_;
    QPromise<Result> promise_;
    QFuture<Result> future_;
};

}  // namespace detail

class StorageEngine {
public:
    explicit StorageEngine(QString dbPath);
    ~StorageEngine();

    StorageEngine(const StorageEngine&) = delete;
    StorageEngine& operator=(const StorageEngine&) = delete;

    // Starts the storage thread and blocks until it has opened (or failed to open) the
    // database. The Database handle itself never leaves that thread.
    std::optional<StorageError> start();

    // Fn: (StorageContext&) -> T. Runs on the storage thread; the returned future is completed
    // there with T (or with the exception Fn threw).
    template <typename Fn>
    QFuture<std::invoke_result_t<Fn, StorageContext&>> submit(StoragePriority priority, Fn&& fn) {
        using Result = std::invoke_result_t<Fn, StorageContext&>;

        auto command = std::make_unique<detail::SubmittedCommand<Result, std::decay_t<Fn>>>(
                priority, std::forward<Fn>(fn));
        QFuture<Result> future = command->future();

        // 02 §4.1 — a rejected submit (closing, no start, or a failed start) returns an
        // immediately canceled future: the command, and with it the promise, is destroyed
        // before the caller receives the future, which is what marks it canceled.
        if (thread_) {
            thread_->enqueue(std::unique_ptr<StorageCommand>(std::move(command)));
        }
        return future;
    }

    // Contract: a command body runs on the storage loop and must never wait on a future it
    // submitted — the loop cannot run the awaited command, so the wait is a deadlock. Callers
    // that need it (SettingsStore::load) wait from their own thread instead.
    //
    // Runs fn on the storage loop after `delay`, on the same lanes as submit(). The bool is false
    // when the work was dropped instead of queued (never started, failed to open, or closing), so
    // a caller that owns a caller-visible future can resolve it rather than leave it pending.
    // Existing fire-and-forget callers may ignore the result.
    bool postAfter(StoragePriority priority, std::chrono::milliseconds delay,
                   std::function<void(StorageContext&)> fn);

    // T1.6 registers the backup abort here. Hooks run on the storage thread during close(),
    // after submissions are rejected and before the queued Background lane is dropped and the
    // WAL is checkpointed (02 §4.1, D-008).
    void addCancelHook(std::function<void()> hook);

    // 02 §4.1 shutdown order: set closing_ → reject submits → run cancel hooks → drop queued
    // Background (destroying their promises cancels their futures) → run queued Interactive to
    // completion → finalize statements → PRAGMA wal_checkpoint(TRUNCATE) → close the handle.
    // Idempotent; blocks until the storage thread has exited, so it must be called from the
    // owner thread and never from inside a command.
    void close();

    // Valid from start() until close() returns, then nullptr. Connect queued; the object lives
    // on the storage thread (T1.4 correction 2).
    //
    // Qt's `signals` keyword macro is object-like (#define signals Q_SIGNALS), so an accessor
    // named `signals` cannot be called from any translation unit that includes Qt. One name,
    // spelled once: consumers connect to storageSignals() from the UI thread.
    StorageSignals* storageSignals();

    StorageStats stats() const;

private:
    QString dbPath_;
    std::unique_ptr<StorageThread> thread_;
    std::optional<StorageError> startupError_;
    bool started_ = false;
    // Hooks registered before start() creates the thread. Draining them at start() is what keeps
    // a service constructed first from losing its shutdown hook (02 §4.1).
    std::vector<std::function<void()>> pendingCancelHooks_;
};

}  // namespace tide::storage
