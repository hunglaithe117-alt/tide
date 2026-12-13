// 02 §4.1 — the two lanes, the starvation guard, per-command delta coalescing, postAfter and
// the diagnostics ring buffer (T1.4).
//
// Every command here goes through StorageEngine; the tests never see a sqlite3 type (T1.3
// correction 2). Commands run on the storage thread, so anything they touch is held by
// shared_ptr: an early REQUIRE return must not leave the thread reading a dead local.
#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QEventLoop>
#include <QFuture>
#include <QObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QVector>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "storage/storage_engine.h"

using tide::storage::StorageContext;
using tide::storage::StorageEngine;
using tide::storage::StoragePriority;
using tide::storage::StorageSignals;
using tide::storage::StorageStats;

namespace {

// QSignalSpy only observes a queued emission while the receiver's thread runs an event loop,
// and Catch2's main has none. Qt allows one application object per process, so whichever test
// TU needs it first creates it and the rest find it.
QCoreApplication* testApplication() {
    if (QCoreApplication::instance() == nullptr) {
        static int argumentCount = 1;
        static char applicationName[] = "tide_tests";
        static char* arguments[] = {applicationName, nullptr};
        static QCoreApplication application(argumentCount, arguments);
        Q_UNUSED(application);
    }
    return QCoreApplication::instance();
}

bool waitFor(const std::function<bool()>& done, int timeoutMs = 10000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// Polls `done` while keeping the calling thread free to deliver queued signals.
bool pumpUntil(const std::function<bool()>& done, int timeoutMs = 10000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// Delivers whatever is already posted to this thread for a fixed window: the observation window
// for "something must not arrive" assertions.
void pumpFor(std::chrono::milliseconds duration) {
    const auto deadline = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < deadline) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

// Parks the storage thread inside a command so the caller can queue work behind a known
// barrier. The destructor opens it, so a failing REQUIRE cannot leave the thread parked.
class Gate {
public:
    ~Gate() { open(); }

    void enter() {
        std::lock_guard<std::mutex> lock(mutex_);
        entered_ = true;
        condition_.notify_all();
    }

    bool entered() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return entered_;
    }

    void wait() {
        std::unique_lock<std::mutex> lock(mutex_);
        condition_.wait(lock, [this] { return open_; });
    }

    void open() {
        std::lock_guard<std::mutex> lock(mutex_);
        open_ = true;
        condition_.notify_all();
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable condition_;
    bool entered_ = false;
    bool open_ = false;
};

// Execution order and wall-clock offset of the commands under test.
class Recorder {
public:
    void record(int id) {
        const auto now = std::chrono::steady_clock::now();
        const auto elapsedMs =
                std::chrono::duration_cast<std::chrono::milliseconds>(now - origin_).count();
        std::lock_guard<std::mutex> lock(mutex_);
        ids_.push_back(id);
        elapsedMs_.push_back(static_cast<qint64>(elapsedMs));
    }

    std::vector<int> ids() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return ids_;
    }

    std::vector<qint64> elapsedMs() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return elapsedMs_;
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return ids_.size();
    }

private:
    const std::chrono::steady_clock::time_point origin_ = std::chrono::steady_clock::now();
    mutable std::mutex mutex_;
    std::vector<int> ids_;
    std::vector<qint64> elapsedMs_;
};

std::string startDetail(const std::optional<tide::storage::StorageError>& error) {
    return error.has_value() ? error->message.toStdString() : std::string{"<started>"};
}

std::vector<qint64> idsOf(const QList<QVariant>& arguments) {
    REQUIRE(arguments.size() == 1);
    const QVector<qint64> ids = arguments.at(0).value<QVector<qint64>>();
    return std::vector<qint64>(ids.begin(), ids.end());
}

}  // namespace

TEST_CASE("test_two_lane_interactive_preempts_queued_background", "[two_lane]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    auto gate = std::make_shared<Gate>();
    auto recorder = std::make_shared<Recorder>();

    auto gateFuture = engine.submit(StoragePriority::Background, [gate](StorageContext&) {
        gate->enter();
        gate->wait();
        return 0;
    });
    REQUIRE(waitFor([&gate] { return gate->entered(); }));

    QVector<QFuture<int>> queued;
    for (int id = 0; id < 20; ++id) {
        queued.append(engine.submit(StoragePriority::Background, [recorder, id](StorageContext&) {
            recorder->record(id);
            return id;
        }));
    }
    queued.append(engine.submit(StoragePriority::Interactive, [recorder](StorageContext&) {
        recorder->record(-1);
        return -1;
    }));

    gate->open();
    for (auto& future : queued) {
        future.waitForFinished();
    }
    gateFuture.waitForFinished();

    const std::vector<int> order = recorder->ids();
    REQUIRE(order.size() == 21);
    // 02 §4.1 — the single Interactive command overtakes all twenty Background ones.
    CHECK(order.front() == -1);
    CHECK(std::count(order.begin() + 1, order.end(), -1) == 0);

    // 21 queued commands plus the gate that parked the thread.
    CHECK(engine.stats().commandCount == 22);
    engine.close();
}

TEST_CASE("test_two_lane_starvation_guard_lets_one_background_through", "[two_lane]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    auto gate = std::make_shared<Gate>();
    auto recorder = std::make_shared<Recorder>();

    auto gateFuture = engine.submit(StoragePriority::Background, [gate](StorageContext&) {
        gate->enter();
        gate->wait();
        return 0;
    });
    REQUIRE(waitFor([&gate] { return gate->entered(); }));

    QVector<QFuture<int>> queued;
    for (int id = 0; id < 9; ++id) {
        queued.append(engine.submit(StoragePriority::Interactive, [recorder, id](StorageContext&) {
            recorder->record(id);
            return id;
        }));
    }
    queued.append(engine.submit(StoragePriority::Background, [recorder](StorageContext&) {
        recorder->record(100);
        return 100;
    }));

    gate->open();
    for (auto& future : queued) {
        future.waitForFinished();
    }
    gateFuture.waitForFinished();

    // 02 §4.1 — eight Interactive commands, one Background command, then the ninth Interactive.
    CHECK(recorder->ids() == std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7, 100, 8});
    engine.close();
}

TEST_CASE("test_two_lane_starvation_guard_ignores_an_empty_background_lane", "[two_lane]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    auto gate = std::make_shared<Gate>();
    auto recorder = std::make_shared<Recorder>();

    // Twenty Interactive commands with nothing in the Background lane. The gate is the
    // twentieth: it parks the thread after the other nineteen have run, so both commands under
    // test are queued behind a known barrier.
    QVector<QFuture<int>> queued;
    for (int id = 0; id < 19; ++id) {
        queued.append(engine.submit(StoragePriority::Interactive, [recorder, id](StorageContext&) {
            recorder->record(id);
            return id;
        }));
    }
    auto gateFuture = engine.submit(StoragePriority::Interactive, [gate](StorageContext&) {
        gate->enter();
        gate->wait();
        return 0;
    });
    REQUIRE(waitFor([&gate] { return gate->entered(); }));

    auto interactive = engine.submit(StoragePriority::Interactive, [recorder](StorageContext&) {
        recorder->record(1000);
        return 1000;
    });
    auto background = engine.submit(StoragePriority::Background, [recorder](StorageContext&) {
        recorder->record(2000);
        return 2000;
    });

    gate->open();
    gateFuture.waitForFinished();
    interactive.waitForFinished();
    background.waitForFinished();

    const std::vector<int> order = recorder->ids();
    REQUIRE(order.size() == 21);
    // An empty Background lane cannot starve, so the guard counter must be 0 here: the one
    // Interactive command queued beside a Background one still runs first (02 §4.1).
    CHECK(order.at(19) == 1000);
    CHECK(order.at(20) == 2000);

    engine.close();
}

TEST_CASE("test_two_lane_future_completes_after_the_deltas_are_emitted", "[two_lane]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    StorageSignals* const storageSignals = engine.storageSignals();
    REQUIRE(storageSignals != nullptr);
    QSignalSpy insertedSpy(storageSignals, &StorageSignals::articlesInserted);
    REQUIRE(insertedSpy.isValid());

    auto gate = std::make_shared<Gate>();
    auto future = engine.submit(StoragePriority::Interactive, [gate](StorageContext& context) {
        context.deltas.inserted({7});
        // Park the command so the continuation is attached while the future is still pending;
        // attaching after completion would let Qt choose a different launch policy.
        gate->enter();
        gate->wait();
        return 0;
    });
    REQUIRE(waitFor([&gate] { return gate->entered(); }));
    REQUIRE_FALSE(future.isFinished());
    // QFuture::then with Launch::Sync runs inline on the storage thread at the moment finish()
    // reports, before the loop can emit anything else — the exact ordering a waiter observes.
    std::atomic<int> insertedAtFinish{-1};
    future.then(QtFuture::Launch::Sync, [&insertedSpy, &insertedAtFinish](int) {
        insertedAtFinish.store(static_cast<int>(insertedSpy.count()));
    });
    gate->open();

    future.waitForFinished();
    // The continuation runs inline inside finish(), which reports completion to the waiter just
    // before it runs; wait for it so the observation itself is not a race.
    REQUIRE(waitFor([&insertedAtFinish] { return insertedAtFinish.load() != -1; }, 2000));

    // 02 §4.1 — the promise is the last thing the loop completes, so the continuation observes
    // the emitted articlesInserted (QSignalSpy is a direct connection).
    CHECK(insertedAtFinish.load() >= 1);
    CHECK(insertedSpy.count() >= 1);

    engine.close();
}

TEST_CASE("test_two_lane_then_continuation_with_a_destroyed_receiver_never_runs", "[two_lane]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    // Phase 4's UI attaches its run-after-this-command callbacks with QFuture::then(receiver,
    // ...), and relies on QFuture's documented contract: a continuation whose context object is
    // destroyed before the future finishes is never invoked. Both attachments below happen from
    // the receiver's thread (this one) while the storage thread is parked inside the command,
    // which is also the shape T1.4 reviewed — attaching from another thread races Qt's own
    // continuation bookkeeping, and TSan flagged exactly that in T1.4.
    auto gate = std::make_shared<Gate>();
    QFuture<int> future = engine.submit(StoragePriority::Interactive, [gate](StorageContext&) {
        gate->enter();
        gate->wait();
        return 1;
    });
    REQUIRE(waitFor([&gate] { return gate->entered(); }));
    REQUIRE_FALSE(future.isFinished());

    std::atomic<int> deadCalls{0};
    auto* receiver = new QObject();
    future.then(receiver, [&deadCalls](int) { deadCalls.fetch_add(1); });
    delete receiver;

    gate->open();
    REQUIRE(waitFor([&future] { return future.isFinished(); }));
    // Whatever the destroyed receiver's continuation could still have posted to this thread is
    // delivered inside this window; running here would also reach a dead lambda's captures.
    pumpFor(std::chrono::milliseconds{200});
    CHECK(deadCalls.load() == 0);

    // Control: the same attachment with a receiver that outlives the command does run, so the
    // assertion above is about the destroyed context and not about `then` being ignored.
    std::atomic<int> liveCalls{0};
    auto liveGate = std::make_shared<Gate>();
    QFuture<int> liveFuture =
            engine.submit(StoragePriority::Interactive, [liveGate](StorageContext&) {
                liveGate->enter();
                liveGate->wait();
                return 2;
            });
    REQUIRE(waitFor([&liveGate] { return liveGate->entered(); }));

    QObject liveReceiver;
    liveFuture.then(&liveReceiver, [&liveCalls](int) { liveCalls.fetch_add(1); });
    liveGate->open();
    REQUIRE(waitFor([&liveFuture] { return liveFuture.isFinished(); }));
    REQUIRE(pumpUntil([&liveCalls] { return liveCalls.load() != 0; }, 5000));
    CHECK(liveCalls.load() == 1);

    engine.close();
}

TEST_CASE("test_two_lane_command_deltas_are_one_signal_per_batch", "[two_lane]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    StorageSignals* const storageSignals = engine.storageSignals();
    REQUIRE(storageSignals != nullptr);
    QSignalSpy insertedSpy(storageSignals, &StorageSignals::articlesInserted);
    QSignalSpy changedSpy(storageSignals, &StorageSignals::articlesChanged);
    QSignalSpy removedSpy(storageSignals, &StorageSignals::articlesRemoved);
    QSignalSpy feedsSpy(storageSignals, &StorageSignals::feedsChanged);
    REQUIRE(insertedSpy.isValid());

    auto batch = engine.submit(StoragePriority::Interactive, [](StorageContext& context) {
        context.deltas.inserted({11, 12});
        context.deltas.inserted({12, 13});
        context.deltas.updated({40});
        context.deltas.updated({41});
        context.deltas.removed({90});
        context.deltas.feedsChanged();
        context.deltas.feedsChanged();
        return 0;
    });
    batch.waitForFinished();

    // One signal of each kind for the whole batch, delivered on this thread by the queued
    // connection (05 §3.1 relies on the coalescing).
    REQUIRE(pumpUntil([&] {
        return insertedSpy.count() + changedSpy.count() + removedSpy.count() + feedsSpy.count() >= 4;
    }));
    CHECK(insertedSpy.count() == 1);
    CHECK(changedSpy.count() == 1);
    CHECK(removedSpy.count() == 1);
    CHECK(feedsSpy.count() == 1);

    CHECK(idsOf(insertedSpy.takeFirst()) == std::vector<qint64>{11, 12, 13});
    CHECK(idsOf(changedSpy.takeFirst()) == std::vector<qint64>{40, 41});
    CHECK(idsOf(removedSpy.takeFirst()) == std::vector<qint64>{90});

    // A second command is a second batch: nesting the deltas of two commands would merge the
    // model patches of unrelated transactions.
    auto second = engine.submit(StoragePriority::Interactive, [](StorageContext& context) {
        context.deltas.inserted({21});
        return 0;
    });
    second.waitForFinished();
    REQUIRE(pumpUntil([&] { return insertedSpy.count() == 1; }));
    CHECK(idsOf(insertedSpy.takeFirst()) == std::vector<qint64>{21});
    CHECK(changedSpy.count() == 0);

    engine.close();
}

TEST_CASE("test_two_lane_post_after_runs_in_delay_order", "[two_lane]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    auto recorder = std::make_shared<Recorder>();
    auto post = [&engine, recorder](int id, int delayMs) {
        engine.postAfter(StoragePriority::Interactive, std::chrono::milliseconds(delayMs),
                         [recorder, id](StorageContext&) { recorder->record(id); });
    };
    // Posted out of order: the loop must order them by due time, not by arrival.
    post(25, 400);
    post(5, 100);
    post(15, 250);

    REQUIRE(waitFor([&recorder] { return recorder->size() == 3; }, 5000));

    CHECK(recorder->ids() == std::vector<int>{5, 15, 25});
    const std::vector<qint64> elapsedMs = recorder->elapsedMs();
    REQUIRE(elapsedMs.size() == 3);
    // Not merely ordered: none of them ran early. The 30 ms slack absorbs timer granularity.
    CHECK(elapsedMs[0] >= 100 - 30);
    CHECK(elapsedMs[1] >= 250 - 30);
    CHECK(elapsedMs[2] >= 400 - 30);

    engine.close();
}

TEST_CASE("test_two_lane_stats_record_every_command", "[two_lane]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    for (int i = 0; i < 5; ++i) {
        auto future = engine.submit(StoragePriority::Interactive, [](StorageContext&) { return 1; });
        future.waitForFinished();
    }

    // The sample is recorded after the promise is completed, so wait for the ring too.
    REQUIRE(waitFor([&engine] { return engine.stats().commandCount == 5; }));

    const StorageStats stats = engine.stats();
    CHECK(stats.commandCount == 5);
    CHECK(stats.sampleCount == 5);
    CHECK(stats.queueDepth == 0);
    CHECK(stats.p50Ms >= 0);
    CHECK(stats.p95Ms >= stats.p50Ms);
    CHECK(stats.maxMs >= stats.p95Ms);

    engine.close();
}
