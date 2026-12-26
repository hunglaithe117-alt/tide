// A command dropped before it ran must report isCanceled(), must not execute, and its
// continuation must never run.
#include <catch2/catch_test_macros.hpp>

#include <QFuture>
#include <QTemporaryDir>
#include <QVector>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include "storage/storage_engine.h"

using tide::storage::StorageContext;
using tide::storage::StorageEngine;
using tide::storage::StoragePriority;

namespace {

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

std::string startDetail(const std::optional<tide::storage::StorageError>& error) {
    return error.has_value() ? error->message.toStdString() : std::string{"<started>"};
}

}  // namespace

TEST_CASE("test_cancel_queued_interactive_completes_its_continuation", "[cancel]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    // Park the loop so the continuation below is attached to a future that cannot complete
    // while it is being attached; the contrast then comes from close() draining the command.
    auto sleeperEntered = std::make_shared<std::atomic<bool>>(false);
    auto sleeper = engine.submit(StoragePriority::Interactive,
                                 [sleeperEntered](StorageContext&) {
                                     *sleeperEntered = true;
                                     std::this_thread::sleep_for(std::chrono::milliseconds(150));
                                     return 0;
                                 });
    REQUIRE(waitFor([&sleeperEntered] { return sleeperEntered->load(); }));

    // The contrast case: the same continuation plumbing must fire for a future that completed,
    // otherwise the zeros asserted below would mean nothing.
    auto ran = std::make_shared<std::atomic<int>>(0);
    auto continuations = std::make_shared<std::atomic<int>>(0);
    auto future = engine.submit(StoragePriority::Interactive, [ran](StorageContext&) {
        ++*ran;
        return 42;
    });
    future.then([continuations](int result) {
        if (result == 42) {
            ++*continuations;
        }
    });

    engine.close();
    sleeper.waitForFinished();

    CHECK(ran->load() == 1);
    CHECK(continuations->load() == 1);
    CHECK(future.isCanceled() == false);
}

TEST_CASE("test_cancel_dropped_background_futures_are_canceled", "[cancel]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    // Park the loop so the three commands below are certainly still queued when close() runs.
    auto sleeperEntered = std::make_shared<std::atomic<bool>>(false);
    auto sleeper = engine.submit(StoragePriority::Interactive,
                                 [sleeperEntered](StorageContext&) {
                                     *sleeperEntered = true;
                                     std::this_thread::sleep_for(std::chrono::milliseconds(200));
                                     return 0;
                                 });
    REQUIRE(waitFor([&sleeperEntered] { return sleeperEntered->load(); }));

    auto ran = std::make_shared<std::atomic<int>>(0);
    auto continuations = std::make_shared<std::atomic<int>>(0);
    QVector<QFuture<int>> queued;
    // close() with ten submissions still queued must neither crash nor hang, and all of them come
    // back canceled.
    for (int id = 0; id < 10; ++id) {
        queued.append(engine.submit(StoragePriority::Background, [ran, id](StorageContext&) {
            ++*ran;
            return id;
        }));
    }
    for (auto& future : queued) {
        future.then([continuations](int) { ++*continuations; });
    }

    engine.close();
    sleeper.waitForFinished();

    for (const auto& future : queued) {
        CHECK(future.isCanceled());
    }
    CHECK(ran->load() == 0);
    CHECK(continuations->load() == 0);
}

TEST_CASE("test_cancel_submit_to_an_engine_that_failed_to_start_is_canceled", "[cancel]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    // The parent directory does not exist, so Database::open() refuses the path.
    StorageEngine engine(dir.filePath(QStringLiteral("missing/dir/tide.db")));
    const auto started = engine.start();
    REQUIRE(started.has_value());

    // A queue that will never drain must not hand out a pending future.
    auto future = engine.submit(StoragePriority::Interactive, [](StorageContext&) { return 1; });
    CHECK(future.isCanceled());
    engine.close();
    engine.close();
    CHECK(engine.storageSignals() == nullptr);
}

TEST_CASE("test_cancel_submit_after_close_never_runs_its_continuation", "[cancel]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);
    engine.close();

    auto ran = std::make_shared<std::atomic<int>>(0);
    auto continuations = std::make_shared<std::atomic<int>>(0);
    auto future = engine.submit(StoragePriority::Interactive, [ran](StorageContext&) {
        ++*ran;
        return 1;
    });
    future.then([continuations](int) { ++*continuations; });

    CHECK(future.isCanceled());
    CHECK(ran->load() == 0);
    CHECK(continuations->load() == 0);
}

TEST_CASE("test_cancel_hook_registered_before_start_still_runs_at_close", "[cancel]") {
    // The hook finishes an in-flight backup before the truncating checkpoint. A hook registered
    // before start() must be kept, or the backup's read transaction stays open and teardown hangs.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    std::atomic<bool> ran{false};
    engine.addCancelHook([&ran] { ran.store(true); });

    const auto started = engine.start();
    INFO(startDetail(started));
    engine.close();

    CHECK(ran.load());
}
