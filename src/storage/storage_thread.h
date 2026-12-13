// The storage thread: one hand-rolled command loop owning the single Database (02 §4.1).
//
// There is no Qt event loop on this thread — no exec(), no QTimer — because the only work it
// may do is a command from one of the two lanes (T1.4 correction 1). run() opens the Database
// itself, so the handle is never constructed on the caller's thread and then read across a
// thread boundary.
//
// The caller-facing facade is StorageEngine; this class is the mechanism it drives.
#pragma once

#include <QString>
#include <QThread>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "storage/database.h"
#include "storage/storage_context.h"
#include "storage/storage_priority.h"
#include "storage/storage_signals.h"

namespace tide::storage {

// Size of the per-command latency ring (02 §4.1 diagnostics). Fixed so stats() never allocates
// on the storage thread's critical path and the memory cost is known.
inline constexpr std::size_t kLatencySampleCapacity = 256;

// One unit of work in a lane. A submitted command carries its QPromise (storage_engine.h); a
// posted command carries nothing. Destroying a command before run() destroys that promise
// before finish(), which is what cancels the caller's QFuture (QPromise's destructor).
class StorageCommand {
public:
    StorageCommand() = default;
    virtual ~StorageCommand() = default;

    StorageCommand(const StorageCommand&) = delete;
    StorageCommand& operator=(const StorageCommand&) = delete;

    virtual StoragePriority priority() const noexcept = 0;

    // Returns true when the body returned normally, so the engine may emit the deltas it
    // recorded. False means it threw: the transaction did not commit and nothing is emitted.
    virtual bool run(StorageContext& context) = 0;

    // Completes the caller's future. The loop calls this after emitDeltas() and the latency
    // sample, so a continuation (or waitForFinished()) never observes a model update that has
    // not been emitted yet (02 §4.1).
    virtual void finish() {}
};

class StorageThread : public QThread {
public:
    explicit StorageThread(QString dbPath);
    ~StorageThread() override;

    StorageThread(const StorageThread&) = delete;
    StorageThread& operator=(const StorageThread&) = delete;

    // Both return false once shutdown has begun; the caller's command is then destroyed, which
    // cancels the QFuture built from it. enqueue() is the zero-delay case of post().
    bool enqueue(std::unique_ptr<StorageCommand> command);
    bool post(StoragePriority priority, std::chrono::milliseconds delay,
              std::unique_ptr<StorageCommand> command);

    // Blocks until run() has opened the database (or failed to) and published the signals.
    std::optional<StorageError> waitUntilReady();

    // Valid from waitUntilReady() until close() returns; nullptr afterwards.
    StorageSignals* signalsObject() const;
    StorageStats stats() const;

    // T1.6's backup abort. Runs on the storage thread during shutdown, before the queued
    // Background commands are dropped and before the checkpoint (D-008), which is the only
    // place a hook may touch the connection. A hook registered after shutdown has begun never
    // runs.
    void addCancelHook(std::function<void()> hook);

    // Idempotent. Sets closing_, rejects further submissions, lets the loop drain, and returns
    // once the database is closed and the thread has exited.
    void shutdown();

protected:
    void run() override;

private:
    void runLoop();

    // Blocks until a lane has work, a deferred command falls due, or closing_ is set.
    std::unique_ptr<StorageCommand> takeNextLocked(std::unique_lock<std::mutex>& lock);
    void promoteDueLocked();
    void pushLocked(StoragePriority priority, std::chrono::milliseconds delay,
                    std::unique_ptr<StorageCommand> command);

    // Runs one command with a fresh CommandDeltas and emits what it recorded. Storage thread.
    bool execute(StorageCommand& command);
    void emitDeltas(CommandDeltas& deltas);
    void recordSampleLocked(qint64 elapsedMs);

    // The 02 §4.1 shutdown sequence. Storage thread, after the loop returns.
    void shutdownSequence();

    const QString dbPath_;

    mutable std::mutex mutex_;
    std::condition_variable workCv_;
    std::condition_variable readyCv_;

    bool ready_ = false;
    bool closing_ = false;  // Written and read under mutex_ by every thread.
    std::optional<StorageError> startupError_;

    std::deque<std::unique_ptr<StorageCommand>> interactive_;
    std::deque<std::unique_ptr<StorageCommand>> background_;
    // postAfter() work, ordered by due time. multiqueue keeps duplicates in insertion order.
    std::multimap<std::chrono::steady_clock::time_point, std::unique_ptr<StorageCommand>> deferred_;
    std::vector<std::function<void()>> cancelHooks_;

    int consecutiveInteractive_ = 0;

    std::array<qint64, kLatencySampleCapacity> samples_{};
    std::size_t sampleNext_ = 0;
    std::size_t sampleCount_ = 0;
    qint64 commandCount_ = 0;

    StorageSignals* signalsPublished_ = nullptr;

    std::atomic<bool> shutdownRequested_{false};

    // Storage thread only: constructed inside run(), destroyed before the thread ends so the
    // QObject is never deleted from a foreign thread.
    std::optional<Database> database_;
    std::unique_ptr<StorageSignals> signals_;
};

}  // namespace tide::storage
