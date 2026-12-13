// 02 §4.1 — shutdown order (T1.4 correction 3): accepted Interactive work finishes, queued
// Background work is canceled rather than run, later submits are canceled, close() is
// idempotent, and the truncating checkpoint leaves no WAL behind.
#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QFuture>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include "storage/migration_runner.h"
#include "storage/storage_engine.h"

using tide::storage::MigrationRunner;
using tide::storage::StorageContext;
using tide::storage::StorageEngine;
using tide::storage::StoragePriority;
using tide::storage::StorageSignals;

namespace {

// See test_two_lane.cpp: one process-wide application object, created on first use, so a
// queued signal can be delivered without an event loop of Catch2's own.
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

bool pumpFor(const std::function<bool()>& done, int timeoutMs) {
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

std::string startDetail(const std::optional<tide::storage::StorageError>& error) {
    return error.has_value() ? error->message.toStdString() : std::string{"<started>"};
}

}  // namespace

TEST_CASE("test_shutdown_runs_queued_interactive_and_drops_background", "[shutdown]") {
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

    // A command already executing is not preemptible: it holds the thread for a moment while
    // the two commands below queue up behind it.
    auto sleeperEntered = std::make_shared<std::atomic<bool>>(false);
    auto sleeper = engine.submit(StoragePriority::Interactive,
                                 [sleeperEntered](StorageContext&) {
                                     *sleeperEntered = true;
                                     std::this_thread::sleep_for(std::chrono::milliseconds(200));
                                     return 0;
                                 });
    REQUIRE(waitFor([&sleeperEntered] { return sleeperEntered->load(); }));

    auto interactiveRan = std::make_shared<std::atomic<bool>>(false);
    auto backgroundRan = std::make_shared<std::atomic<bool>>(false);
    auto postedRan = std::make_shared<std::atomic<bool>>(false);
    auto hookRan = std::make_shared<std::atomic<bool>>(false);
    auto interactive = engine.submit(StoragePriority::Interactive,
                                     [interactiveRan](StorageContext&) {
                                         *interactiveRan = true;
                                         return 0;
                                     });
    auto background = engine.submit(StoragePriority::Background,
                                    [backgroundRan](StorageContext& context) {
                                        *backgroundRan = true;
                                        // Would prove itself through this signal if it ran.
                                        context.deltas.inserted({1});
                                        return 0;
                                    });
    // Posted work falls due while close() is waiting for the sleeper; it must be dropped rather
    // than promoted into the Interactive lane the shutdown drain runs.
    engine.postAfter(StoragePriority::Interactive, std::chrono::milliseconds(50),
                     [postedRan](StorageContext&) { *postedRan = true; });
    engine.addCancelHook([hookRan] { *hookRan = true; });

    engine.close();

    CHECK(interactiveRan->load());
    CHECK_FALSE(backgroundRan->load());
    CHECK_FALSE(postedRan->load());
    CHECK(hookRan->load());
    CHECK_FALSE(interactive.isCanceled());
    // Dropping the queued Background command destroys its promise, which cancels the future
    // (T1.4 correction 3).
    CHECK(background.isCanceled());

    sleeper.waitForFinished();
    CHECK_FALSE(pumpFor([&insertedSpy] { return insertedSpy.count() > 0; }, 100));
    CHECK(insertedSpy.count() == 0);
}

TEST_CASE("test_shutdown_submit_after_close_is_canceled", "[shutdown]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    engine.close();
    CHECK(engine.storageSignals() == nullptr);

    // 02 §4.1 — a submit() after close() is never enqueued and never touches the closed handle.
    auto ran = std::make_shared<std::atomic<int>>(0);
    auto future = engine.submit(StoragePriority::Interactive, [ran](StorageContext&) {
        ++*ran;
        return 7;
    });
    CHECK(future.isCanceled());

    auto continuations = std::make_shared<std::atomic<int>>(0);
    future.then([continuations](int) { ++*continuations; });
    CHECK(continuations->load() == 0);
    CHECK(ran->load() == 0);
}

TEST_CASE("test_shutdown_is_idempotent", "[shutdown]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    auto ran = std::make_shared<std::atomic<int>>(0);
    engine.submit(StoragePriority::Interactive, [ran](StorageContext&) {
        ++*ran;
        return 0;
    }).waitForFinished();
    REQUIRE(ran->load() == 1);

    engine.close();
    engine.close();
    engine.close();

    CHECK(ran->load() == 1);
    CHECK(engine.storageSignals() == nullptr);
    CHECK(engine.stats().commandCount >= 1);
}

TEST_CASE("test_shutdown_checkpoint_leaves_no_wal_file", "[shutdown]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("tide.db"));
    StorageEngine engine(path);
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    // A migration is the smallest real write available through the engine, and it is enough to
    // make SQLite create the WAL file.
    auto migrated = engine.submit(StoragePriority::Interactive, [](StorageContext& context) {
        return MigrationRunner(tide::storage::defaultMigrations()).run(context.db);
    });
    const auto migrationResult = migrated.result();
    const std::string migrationDetail =
            migrationResult.has_value() ? migrationResult->message.toStdString()
                                        : std::string{"<migrated>"};
    INFO(migrationDetail);
    REQUIRE(migrationResult == std::nullopt);
    REQUIRE(QFile::exists(path + QStringLiteral("-wal")));

    // 02 §4.1 / 02 §6.3 — shutdown truncates the log before closing, so the next start opens an
    // empty one and a backup's read transaction cannot leave it behind.
    engine.close();

    CHECK_FALSE(QFile::exists(path + QStringLiteral("-wal")));
    CHECK(QFile::exists(path));
}
