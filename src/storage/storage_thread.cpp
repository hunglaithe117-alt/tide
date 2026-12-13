#include "storage/storage_thread.h"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <utility>

#include "core/log.h"

namespace tide::storage {
namespace {

// 02 §4.1 — after this many consecutive Interactive commands, the next Background command runs
// even if Interactive work is still queued. Without it, a sustained UI stream (scroll paging,
// mark-all-read) starves ingest and retention for as long as the user is active.
constexpr int kStarvationGuard = 8;

// Nearest-rank percentile of a sorted sample, which is what a latency histogram is read as:
// "95 % of commands were at most p95Ms". Index 0 for a non-positive percentile.
std::size_t percentileIndex(std::size_t count, int percentile) {
    if (count == 0) {
        return 0;
    }
    const std::size_t rank =
            (static_cast<std::size_t>(percentile) * count + 99U) / 100U;
    return std::min(rank == 0 ? std::size_t{0} : rank - 1U, count - 1U);
}

qint64 elapsedMilliseconds(std::chrono::steady_clock::time_point start) {
    return static_cast<qint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now() - start)
                                       .count());
}

}  // namespace

StorageThread::StorageThread(QString dbPath) : dbPath_(std::move(dbPath)) {}

StorageThread::~StorageThread() {
    // shutdown() destroys the Database and the signals object on the storage thread; the
    // QThread destructor must never observe a running thread.
    shutdown();
}

void StorageThread::run() {
    StorageError openError;
    std::optional<Database> database = Database::open(dbPath_, &openError);
    if (!database.has_value()) {
        std::lock_guard<std::mutex> lock(mutex_);
        startupError_ = std::move(openError);
        ready_ = true;
        readyCv_.notify_all();
        return;
    }
    database_ = std::move(*database);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Created here, on the thread that will emit from it (T1.4 correction 2).
        signals_ = std::make_unique<StorageSignals>();
        signalsPublished_ = signals_.get();
        ready_ = true;
    }
    readyCv_.notify_all();

    runLoop();
    shutdownSequence();
}

std::optional<StorageError> StorageThread::waitUntilReady() {
    std::unique_lock<std::mutex> lock(mutex_);
    readyCv_.wait(lock, [this] { return ready_; });
    return startupError_;
}

bool StorageThread::enqueue(std::unique_ptr<StorageCommand> command) {
    if (!command) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // A pool that never opened its database drains nothing, so accepting work would leave
        // the caller's future pending forever instead of canceled.
        if (closing_ || startupError_.has_value()) {
            // Falling out of this scope destroys the command (and its promise) without the
            // queue lock held, because the promise destructor runs continuations.
            return false;
        }
        pushLocked(command->priority(), std::chrono::milliseconds{0}, std::move(command));
    }
    workCv_.notify_all();
    return true;
}

bool StorageThread::post(StoragePriority priority, std::chrono::milliseconds delay,
                         std::unique_ptr<StorageCommand> command) {
    if (!command) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (closing_ || startupError_.has_value()) {
            return false;
        }
        pushLocked(priority, delay, std::move(command));
    }
    workCv_.notify_all();
    return true;
}

void StorageThread::addCancelHook(std::function<void()> hook) {
    if (!hook) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (closing_) {
        return;
    }
    cancelHooks_.push_back(std::move(hook));
}

StorageSignals* StorageThread::signalsObject() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return signalsPublished_;
}

StorageStats StorageThread::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);

    StorageStats result;
    result.commandCount = commandCount_;
    result.sampleCount = static_cast<qint64>(sampleCount_);
    result.queueDepth =
            static_cast<int>(interactive_.size() + background_.size() + deferred_.size());
    if (sampleCount_ == 0) {
        return result;
    }

    std::array<qint64, kLatencySampleCapacity> sorted = samples_;
    std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(sampleCount_));
    result.maxMs = sorted[sampleCount_ - 1];
    result.p50Ms = sorted[percentileIndex(sampleCount_, 50)];
    result.p95Ms = sorted[percentileIndex(sampleCount_, 95)];
    return result;
}

void StorageThread::shutdown() {
    bool expected = false;
    if (!shutdownRequested_.compare_exchange_strong(expected, true)) {
        // A second close(): only make sure the first one has finished.
        wait();
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        closing_ = true;
    }
    workCv_.notify_all();
    wait();
}

void StorageThread::runLoop() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        std::unique_ptr<StorageCommand> command = takeNextLocked(lock);
        if (!command) {
            return;  // shutdown requested while idle
        }
        lock.unlock();
        const auto commandStart = std::chrono::steady_clock::now();
        execute(*command);
        const qint64 elapsedMs = elapsedMilliseconds(commandStart);
        lock.lock();
        recordSampleLocked(elapsedMs);
        lock.unlock();
        // The caller's future is completed last: waitForFinished() and every continuation then
        // observe the deltas and the recorded sample (02 §4.1). The lock is dropped because an
        // inline continuation may call stats().
        command->finish();
        command.reset();
        lock.lock();
    }
}

std::unique_ptr<StorageCommand> StorageThread::takeNextLocked(
        std::unique_lock<std::mutex>& lock) {
    for (;;) {
        // Closing wins over promotion: a deferred command that fell due during close() must not
        // be moved into a lane, where the Interactive drain would run it (T1.4 correction 1).
        if (closing_) {
            return nullptr;
        }
        promoteDueLocked();
        if (closing_) {
            return nullptr;
        }

        const bool haveInteractive = !interactive_.empty();
        const bool haveBackground = !background_.empty();
        if (!haveInteractive && !haveBackground) {
            // Wake on new work, on shutdown, or on a newly posted deferred command; the timed
            // wait below then re-evaluates the earliest deadline from the top of the loop.
            if (deferred_.empty()) {
                workCv_.wait(lock, [this] {
                    return closing_ || !interactive_.empty() || !background_.empty() ||
                           !deferred_.empty();
                });
            } else {
                workCv_.wait_until(lock, deferred_.begin()->first);
            }
            continue;
        }

        // 02 §4.1 scheduling rule: Interactive drains first, with one Background command after
        // eight consecutive Interactive ones so neither lane can starve the other. Only an
        // Interactive command that displaced queued Background work counts towards the guard;
        // with no Background lane there is nothing to starve, so the counter is reset instead of
        // growing without bound.
        if (haveInteractive && (!haveBackground || consecutiveInteractive_ < kStarvationGuard)) {
            consecutiveInteractive_ = haveBackground ? consecutiveInteractive_ + 1 : 0;
            std::unique_ptr<StorageCommand> command = std::move(interactive_.front());
            interactive_.pop_front();
            return command;
        }

        consecutiveInteractive_ = 0;
        std::unique_ptr<StorageCommand> command = std::move(background_.front());
        background_.pop_front();
        return command;
    }
}

void StorageThread::promoteDueLocked() {
    const auto now = std::chrono::steady_clock::now();
    while (!deferred_.empty() && deferred_.begin()->first <= now) {
        auto node = deferred_.extract(deferred_.begin());
        std::unique_ptr<StorageCommand> command = std::move(node.mapped());
        // The lane follows the command's own priority, so a posted Background tick queues
        // behind accepted Background work and an Interactive one behind UI work.
        if (command->priority() == StoragePriority::Interactive) {
            interactive_.push_back(std::move(command));
        } else {
            background_.push_back(std::move(command));
        }
    }
}

void StorageThread::pushLocked(StoragePriority priority, std::chrono::milliseconds delay,
                               std::unique_ptr<StorageCommand> command) {
    if (delay <= std::chrono::milliseconds{0}) {
        if (priority == StoragePriority::Interactive) {
            interactive_.push_back(std::move(command));
        } else {
            background_.push_back(std::move(command));
        }
        return;
    }
    deferred_.emplace(std::chrono::steady_clock::now() + delay, std::move(command));
}

bool StorageThread::execute(StorageCommand& command) {
    CommandDeltas deltas;
    StorageContext context{*database_, deltas};
    const bool completed = command.run(context);
    if (completed) {
        emitDeltas(deltas);
    }
    return completed;
}

void StorageThread::emitDeltas(CommandDeltas& deltas) {
    if (!signals_ || deltas.empty()) {
        return;
    }
    QVector<qint64> inserted = deltas.takeInserted();
    QVector<qint64> updated = deltas.takeUpdated();
    QVector<qint64> removed = deltas.takeRemoved();
    const bool feedsChanged = deltas.takeFeedsChanged();

    // Inserted before changed before removed: the list model resolves ids against the rows it
    // already has, so an insert that is later updated in the same batch lands correctly.
    if (!inserted.isEmpty()) {
        emit signals_->articlesInserted(inserted);
    }
    if (!updated.isEmpty()) {
        emit signals_->articlesChanged(updated);
    }
    if (!removed.isEmpty()) {
        emit signals_->articlesRemoved(removed);
    }
    if (feedsChanged) {
        emit signals_->feedsChanged();
    }
}

void StorageThread::recordSampleLocked(qint64 elapsedMs) {
    samples_[sampleNext_] = elapsedMs;
    sampleNext_ = (sampleNext_ + 1) % kLatencySampleCapacity;
    if (sampleCount_ < kLatencySampleCapacity) {
        ++sampleCount_;
    }
    ++commandCount_;
}

void StorageThread::shutdownSequence() {
    // 1. Cancel hooks (T1.6's backup). They run on the storage thread because they may touch
    //    the connection, and before the checkpoint because an open backup read transaction
    //    makes a truncating checkpoint a no-op (02 §6.3, D-008).
    std::vector<std::function<void()>> hooks;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        hooks.swap(cancelHooks_);
    }
    for (const auto& hook : hooks) {
        // A hook that throws would propagate out of run() and terminate the process, and it
        // would also skip the checkpoint. Contain it and keep shutting down.
        try {
            hook();
        } catch (const std::exception& error) {
            core::Logger::get("db")->warn("storage: cancel hook threw: {}", error.what());
        } catch (...) {
            core::Logger::get("db")->warn(
                "storage: cancel hook threw a non-standard exception");
        }
    }

    // 2. Queued Background work is dropped, not run: destroying the command destroys its
    //    QPromise before finish(), which cancels the caller's future (02 §4.1). Deferred work
    //    is dropped too — a posted command must not run once close() has started.
    std::deque<std::unique_ptr<StorageCommand>> dropped;
    std::multimap<std::chrono::steady_clock::time_point, std::unique_ptr<StorageCommand>>
            droppedDeferred;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        dropped.swap(background_);
        droppedDeferred.swap(deferred_);
    }
    dropped.clear();
    droppedDeferred.clear();

    // 3. Accepted Interactive commands still run to completion.
    for (;;) {
        std::unique_ptr<StorageCommand> command;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (interactive_.empty()) {
                break;
            }
            command = std::move(interactive_.front());
            interactive_.pop_front();
        }
        const auto commandStart = std::chrono::steady_clock::now();
        execute(*command);
        const qint64 elapsedMs = elapsedMilliseconds(commandStart);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            recordSampleLocked(elapsedMs);
        }
        // As in runLoop(): finish after the deltas and the sample, with mutex_ released.
        command->finish();
        command.reset();
    }

    if (!database_.has_value()) {
        std::lock_guard<std::mutex> lock(mutex_);
        signalsPublished_ = nullptr;
        signals_.reset();
        return;
    }

    // 4. Finalize every cached statement, 5. truncate the WAL, 6. close the handle (02 §4.1).
    if (const auto failure = database_->finalizeStatements(); failure.has_value()) {
        core::Logger::get("db")->warn("tide storage: finalizing statements before close failed: {}",
                                      failure->message.toStdString());
    }
    if (const auto failure = database_->walCheckpoint(WalCheckpoint::Truncate); failure.has_value()) {
        core::Logger::get("db")->warn(
            "tide storage: the shutdown checkpoint did not complete: {}",
            failure->message.toStdString());
    }
    if (const auto failure = database_->close(); failure.has_value()) {
        core::Logger::get("db")->warn("tide storage: closing the database failed: {}",
                                      failure->message.toStdString());
    }
    database_.reset();

    // The signals object belongs to this thread; it must not outlive run().
    {
        std::lock_guard<std::mutex> lock(mutex_);
        signalsPublished_ = nullptr;
    }
    signals_.reset();
}

}  // namespace tide::storage
