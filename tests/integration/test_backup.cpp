// 08 §4 test 7 — chunked online backup during writes, its failure paths, rotation and the
// nightly maintenance sequence (02 §6.3, D-008).
//
// The tests drive BackupService/MaintenanceService through StorageEngine and open the finished
// snapshot with Database::open, so no test includes <sqlite3.h> or links SQLite3 (T1.3
// correction 2). A snapshot is validated the way a user would use it: opened standalone, then
// checked with PRAGMA integrity_check and the FTS5 integrity-check behind Database::integrityCheck.
#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFuture>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QVector>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

#include "core/hash.h"
#include "storage/backup_service.h"
#include "storage/database.h"
#include "storage/maintenance_service.h"
#include "storage/migration_runner.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/storage_engine.h"
#include "storage/storage_priority.h"

using tide::storage::ArticleRepository;
using tide::storage::BackupOptions;
using tide::storage::BackupResult;
using tide::storage::BackupService;
using tide::storage::Database;
using tide::storage::FeedRepository;
using tide::storage::IngestArticle;
using tide::storage::MaintenanceOptions;
using tide::storage::MaintenanceReport;
using tide::storage::MaintenanceService;
using tide::storage::MigrationRunner;
using tide::storage::StorageContext;
using tide::storage::StorageEngine;
using tide::storage::StorageError;
using tide::storage::StoragePriority;
using tide::storage::UpsertOutcome;
using tide::storage::WalCheckpoint;

namespace {

constexpr qint64 kNow = 1800000000;

// QMetaObject::invokeMethod(..., Qt::QueuedConnection) and QSignalSpy both need an application
// object; whichever TU asks first creates it (Qt allows one per process).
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

std::string startDetail(const std::optional<StorageError>& error) {
    return error.has_value() ? error->message.toStdString() : std::string{"<started>"};
}

QString migratedDatabase(const QTemporaryDir& dir) {
    const QString path = dir.filePath(QStringLiteral("tide.db"));
    StorageError error;
    auto db = Database::open(path, &error);
    REQUIRE(db.has_value());
    const auto migrated = MigrationRunner(tide::storage::defaultMigrations()).run(*db);
    INFO(startDetail(migrated));
    REQUIRE(migrated == std::nullopt);
    REQUIRE(db->close() == std::nullopt);
    return path;
}

template <typename T>
bool waitFuture(const QFuture<T>& future, int timeoutMs = 30000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!future.isFinished()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

bool waitForFile(const QString& path, int timeoutMs = 5000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!QFile::exists(path)) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// Every snapshot or half-written snapshot in a backup directory.
QStringList backupFiles(const QString& directory) {
    QDir dir(directory);
    if (!dir.exists()) {
        return {};
    }
    return dir.entryList({QStringLiteral("tide-*.db"), QStringLiteral("tide-*.db.tmp")},
                         QDir::Files, QDir::Name);
}

qint64 createFeed(StorageEngine& engine, const QString& key) {
    auto future = engine.submit(StoragePriority::Interactive, [key](StorageContext& context) {
        tide::Feed feed;
        feed.url = QStringLiteral("https://example.test/") + key;
        feed.urlKey = key;
        feed.title = QStringLiteral("Feed %1").arg(key);
        feed.createdAt = kNow;
        feed.updatedAt = kNow;
        qint64 id = 0;
        if (auto error = FeedRepository(context.db).insert(feed, &id)) {
            throw std::runtime_error(error->message.toStdString());
        }
        return id;
    });
    future.waitForFinished();
    return future.result();
}

// One transaction per command would compete with the backup's source read transaction; these
// are the same autocommit upserts ingest uses, so the writes are exactly what the live app does.
int insertArticles(StorageContext& context, qint64 feedId, int firstNumber, int count) {
    ArticleRepository articles(context.db);
    for (int index = 0; index < count; ++index) {
        const int number = firstNumber + index;
        IngestArticle item;
        item.guid = QStringLiteral("guid-%1").arg(number);
        item.url = QStringLiteral("https://example.test/a/%1").arg(number);
        item.title = QStringLiteral("Title %1").arg(number);
        item.contentText = QStringLiteral("body token%1").arg(number);
        item.hash = tide::core::articleDuplicateHash(item.title, item.contentText);
        item.publishedAt = kNow - number;
        UpsertOutcome outcome;
        if (auto error = articles.upsert(feedId, item, kNow, 0, &outcome)) {
            throw std::runtime_error(error->message.toStdString());
        }
    }
    return count;
}

void fillArticles(StorageEngine& engine, qint64 feedId, int count) {
    auto future = engine.submit(StoragePriority::Interactive,
                                [feedId, count](StorageContext& context) {
                                    return insertArticles(context, feedId, 0, count);
                                });
    future.waitForFinished();
    REQUIRE(future.result() == count);
}

// Delivers whatever the storage thread posted to this thread (a backup signal or a deferred
// retry) for the given window.
void pumpFor(std::chrono::milliseconds duration) {
    const auto deadline = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < deadline) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
}

// Runs the calling thread's event loop until `done` holds: a queued backup signal is only
// delivered while this thread is pumping.
bool pumpUntil(const std::function<bool()>& done, int timeoutMs = 5000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{timeoutMs};
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return true;
}

bool pumpUntilDrained(StorageEngine& engine, int timeoutMs = 5000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds{timeoutMs};
    while (engine.stats().queueDepth > 0) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    return true;
}

}  // namespace

TEST_CASE("test_backup_during_writes_opens_standalone_and_passes_integrity", "[backup]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    const qint64 feedId = createFeed(engine, QStringLiteral("k1"));

    BackupOptions options;
    options.directory = dir.filePath(QStringLiteral("backups"));
    options.pagesPerStep = 8;
    options.maxDuration = std::chrono::seconds{60};
    options.autoRetry = false;
    BackupService backup(engine, options);

    // 08 §4 test 7 — the snapshot is taken while rows keep arriving. The first tick is already
    // queued, so the write commands below run between subsequent ticks.
    const QFuture<BackupResult> snapshot = backup.backupNow(QStringLiteral("snapshot"));

    QVector<QFuture<int>> writes;
    for (int chunk = 0; chunk < 10; ++chunk) {
        writes.append(engine.submit(StoragePriority::Background,
                                    [feedId, chunk](StorageContext& context) {
                                        return insertArticles(context, feedId, chunk * 20, 20);
                                    }));
    }

    REQUIRE(waitFuture(snapshot));
    const BackupResult result = snapshot.result();
    INFO(result.reason.toStdString());
    CHECK(result.ok);
    CHECK(result.path.endsWith(QStringLiteral(".db")));

    for (auto& write : writes) {
        REQUIRE(waitFuture(write));
        CHECK(write.result() == 20);
    }

    // 02 §6.3 — once the backup has finished, the source's read transaction is gone, so a
    // truncating checkpoint is no longer a no-op.
    auto checkpoint = engine.submit(StoragePriority::Interactive, [](StorageContext& context) {
        return context.db.walCheckpoint(WalCheckpoint::Truncate);
    });
    REQUIRE(waitFuture(checkpoint));
    const std::optional<StorageError> checkpointResult = checkpoint.result();
    INFO((checkpointResult.has_value() ? checkpointResult->message.toStdString()
                                       : std::string{"<checkpoint ok>"}));
    CHECK(checkpointResult == std::nullopt);

    engine.close();

    // The snapshot is a standalone database: open it without the source connection and run both
    // integrity checks on it.
    StorageError error;
    auto snapshotDb = Database::open(result.path, &error);
    INFO(error.message.toStdString());
    REQUIRE(snapshotDb.has_value());
    const std::optional<StorageError> integrity = snapshotDb->integrityCheck();
    INFO((integrity.has_value() ? integrity->message.toStdString()
                                : std::string{"<integrity ok>"}));
    CHECK(integrity == std::nullopt);
    REQUIRE(snapshotDb->close() == std::nullopt);
}

TEST_CASE("test_backup_wall_clock_cap_aborts_and_leaves_no_temporary_file", "[backup]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    BackupOptions options;
    options.directory = dir.filePath(QStringLiteral("backups"));
    options.maxDuration = std::chrono::milliseconds{0};
    options.autoRetry = false;
    BackupService backup(engine, options);

    const QFuture<BackupResult> future = backup.backupNow(QStringLiteral("capped"));
    REQUIRE(waitFuture(future));
    const BackupResult result = future.result();
    CHECK_FALSE(result.ok);
    INFO(result.reason.toStdString());
    CHECK(result.reason.contains(QStringLiteral("wall-clock")));
    CHECK_FALSE(backup.inFlight());
    // The attempt created the .tmp, opened the destination and backup handles, then hit the cap:
    // both handles are finished and the .tmp is deleted.
    CHECK(backupFiles(options.directory).isEmpty());
    engine.close();
}

TEST_CASE("test_backup_rotation_keeps_the_newest_three_snapshots", "[backup]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    BackupOptions options;
    options.directory = dir.filePath(QStringLiteral("backups"));
    options.autoRetry = false;
    BackupService backup(engine, options);

    QStringList completed;
    for (int index = 1; index <= 4; ++index) {
        const QString stamp = QStringLiteral("20260101-00000%1").arg(index);
        const QFuture<BackupResult> future = backup.backupNow(stamp);
        REQUIRE(waitFuture(future));
        const BackupResult result = future.result();
        INFO(result.reason.toStdString());
        REQUIRE(result.ok);
        completed.append(result.path);
    }

    const QStringList files = backupFiles(options.directory);
    REQUIRE(files.size() == 3);
    CHECK(QFile::exists(completed.at(1)));
    CHECK(QFile::exists(completed.at(2)));
    CHECK(QFile::exists(completed.at(3)));
    // The oldest snapshot was pruned by the newest completion.
    CHECK_FALSE(QFile::exists(completed.at(0)));
    engine.close();
}

TEST_CASE("test_backup_cancel_hook_aborts_an_in_flight_backup", "[backup]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    BackupOptions options;
    options.directory = dir.filePath(QStringLiteral("backups"));
    options.pagesPerStep = 1;
    options.interStepDelay = std::chrono::milliseconds{1000};
    options.autoRetry = false;
    BackupService backup(engine, options);

    const QFuture<BackupResult> future = backup.backupNow(QStringLiteral("canceled"));
    REQUIRE(waitForFile(dir.filePath(QStringLiteral("backups/tide-canceled.db.tmp"))));
    CHECK(backup.inFlight());

    // Shutdown runs the registered hook before wal_checkpoint(TRUNCATE), which finishes the
    // backup handle and deletes the .tmp; the tests observe the file system afterwards.
    engine.close();

    CHECK_FALSE(backup.inFlight());
    CHECK(backupFiles(options.directory).isEmpty());
    // The future was completed by the hook, not left pending.
    CHECK(future.isFinished());
    CHECK_FALSE(future.result().ok);
}

TEST_CASE("test_backup_capacity_precheck_refuses_before_creating_a_file", "[backup]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    BackupOptions options;
    options.directory = dir.filePath(QStringLiteral("backups"));
    options.reserveBytes = 1LL << 60;  // More free space than any test volume has.
    options.autoRetry = false;
    BackupService backup(engine, options);

    const QFuture<BackupResult> future = backup.backupNow(QStringLiteral("capacity"));
    REQUIRE(waitFuture(future));
    const BackupResult result = future.result();
    CHECK_FALSE(result.ok);
    INFO(result.reason.toStdString());
    CHECK(result.reason.contains(QStringLiteral("disk space")));
    CHECK(backupFiles(options.directory).isEmpty());
    engine.close();
}

TEST_CASE("test_backup_completed_signal_arrives_once_on_the_owning_thread", "[backup]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    BackupOptions options;
    options.directory = dir.filePath(QStringLiteral("backups"));
    options.pagesPerStep = 64;
    options.autoRetry = false;
    BackupService backup(engine, options);

    // The queued QMetaObject::invokeMethod in finishAttempt() is the UAF fix: the signal is
    // posted to the service's own thread instead of emitted from the storage thread, and it is
    // posted exactly once per attempt.
    QThread* const ownerThread = QThread::currentThread();
    QThread* emissionThread = nullptr;
    QObject::connect(&backup, &BackupService::backupCompleted, &backup,
                     [&emissionThread] { emissionThread = QThread::currentThread(); },
                     Qt::DirectConnection);
    QSignalSpy completedSpy(&backup, &BackupService::backupCompleted);
    QSignalSpy failedSpy(&backup, &BackupService::backupFailed);
    REQUIRE(completedSpy.isValid());
    REQUIRE(failedSpy.isValid());

    const QFuture<BackupResult> future = backup.backupNow(QStringLiteral("signaled"));
    REQUIRE(waitFuture(future));
    const BackupResult result = future.result();
    INFO(result.reason.toStdString());
    REQUIRE(result.ok);

    REQUIRE(pumpUntil([&completedSpy] { return completedSpy.count() >= 1; }));
    // A second post would land inside this window; "exactly one" is checked afterwards.
    pumpFor(std::chrono::milliseconds{200});
    REQUIRE(!completedSpy.isEmpty());
    CHECK(completedSpy.count() == 1);
    CHECK(completedSpy.at(0).at(0).toString() == result.path);
    CHECK(failedSpy.count() == 0);

    // A queued emission can only arrive on the owning thread, and the direct-connection probe
    // proves it did: the receiver ran here, not on the storage thread.
    CHECK(emissionThread == ownerThread);
    CHECK(emissionThread == QThread::currentThread());
    engine.close();
}

TEST_CASE("test_backup_failed_signal_carries_the_reason_once_on_the_owning_thread", "[backup]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    BackupOptions options;
    options.directory = dir.filePath(QStringLiteral("backups"));
    // The capacity pre-check refuses before a file exists, so the attempt fails with a reason
    // the signal has to carry.
    options.reserveBytes = 1LL << 60;
    options.autoRetry = false;
    BackupService backup(engine, options);

    QThread* const ownerThread = QThread::currentThread();
    QThread* emissionThread = nullptr;
    QObject::connect(&backup, &BackupService::backupFailed, &backup,
                     [&emissionThread] { emissionThread = QThread::currentThread(); },
                     Qt::DirectConnection);
    QSignalSpy completedSpy(&backup, &BackupService::backupCompleted);
    QSignalSpy failedSpy(&backup, &BackupService::backupFailed);
    REQUIRE(completedSpy.isValid());
    REQUIRE(failedSpy.isValid());

    const QFuture<BackupResult> future = backup.backupNow(QStringLiteral("refused"));
    REQUIRE(waitFuture(future));
    const BackupResult result = future.result();
    INFO(result.reason.toStdString());
    REQUIRE_FALSE(result.ok);

    REQUIRE(pumpUntil([&failedSpy] { return failedSpy.count() >= 1; }));
    pumpFor(std::chrono::milliseconds{200});
    REQUIRE(!failedSpy.isEmpty());
    CHECK(failedSpy.count() == 1);
    const QString reason = failedSpy.at(0).at(0).toString();
    CHECK_FALSE(reason.isEmpty());
    CHECK(reason == result.reason);
    CHECK(completedSpy.count() == 0);

    CHECK(emissionThread == ownerThread);
    CHECK(emissionThread == QThread::currentThread());
    engine.close();
}

TEST_CASE("test_maintenance_runs_the_nightly_sequence_twice", "[backup]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    const qint64 feedId = createFeed(engine, QStringLiteral("k1"));
    fillArticles(engine, feedId, 50);

    BackupOptions options;
    options.directory = dir.filePath(QStringLiteral("backups"));
    options.pagesPerStep = 64;
    options.autoRetry = false;
    MaintenanceService maintenance(engine, options);

    MaintenanceOptions run;
    run.nowEpoch = kNow;

    const QFuture<MaintenanceReport> firstFuture = maintenance.runOnce(run);
    REQUIRE(waitFuture(firstFuture));
    const MaintenanceReport first = firstFuture.result();
    INFO(first.ftsError.toStdString());
    INFO(first.maintenanceError.toStdString());
    INFO(first.backupError.toStdString());
    CHECK(first.ok());
    CHECK(first.ftsOk);
    CHECK_FALSE(first.ftsRebuilt);
    CHECK(first.vacuumOk);
    CHECK(first.optimizeOk);
    CHECK(first.backupAttempted);
    CHECK(first.backupOk);
    CHECK(QFile::exists(first.backupPath));

    // 02 §6.3 — the sequence is idempotent; a second pass checks the index again, vacuums a
    // no-op and takes a fresh snapshot.
    const QFuture<MaintenanceReport> secondFuture = maintenance.runOnce(run);
    REQUIRE(waitFuture(secondFuture));
    const MaintenanceReport second = secondFuture.result();
    INFO(second.backupError.toStdString());
    CHECK(second.ok());
    CHECK(second.backupOk);
    CHECK(QFile::exists(second.backupPath));
    CHECK(second.backupPath != first.backupPath);
    CHECK(backupFiles(options.directory).size() == 2);
    engine.close();
}

TEST_CASE("test_backup_destroyed_before_its_auto_retry_does_not_reach_a_dead_service",
          "[backup]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    BackupOptions options;
    options.directory = dir.filePath(QStringLiteral("backups"));
    // The capacity pre-check refuses before any file is created, so the failing attempt arms the
    // auto-retry and the service is destroyed while that retry is still deferred.
    options.reserveBytes = 1LL << 60;
    options.retryDelay = std::chrono::milliseconds{50};

    auto backup = std::make_unique<BackupService>(engine, options);
    const QFuture<BackupResult> first = backup->backupNow(QStringLiteral("retry"));
    REQUIRE(waitFuture(first));
    REQUIRE_FALSE(first.result().ok);
    backup.reset();

    // Past the retry delay the posted retry runs with no owner left. Reaching the assertions
    // below is the liveness check: the old owner-dereferencing lambda crashed the storage thread
    // here, and the queued backupFailed is discarded with the destroyed object instead.
    pumpFor(std::chrono::milliseconds{400});

    auto probe = engine.submit(StoragePriority::Interactive, [](StorageContext&) { return 42; });
    REQUIRE(waitFuture(probe));
    CHECK(probe.result() == 42);
    CHECK(backupFiles(options.directory).isEmpty());
    engine.close();
}

TEST_CASE("test_backup_on_a_never_started_engine_resolves_a_failure_future", "[backup]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));

    BackupOptions options;
    options.directory = dir.filePath(QStringLiteral("backups"));
    BackupService backup(engine, options);

    // Nothing will ever run the posted tick, so the attempt must complete here. The bounded wait
    // fails the test instead of hanging it.
    const QFuture<BackupResult> future = backup.backupNow(QStringLiteral("no-engine"));
    REQUIRE(waitFuture(future, 5000));
    const BackupResult result = future.result();
    CHECK_FALSE(result.ok);
    INFO(result.reason.toStdString());
    CHECK(result.reason.contains(QStringLiteral("not accepting work")));
    CHECK_FALSE(backup.inFlight());
}

TEST_CASE("test_backup_after_engine_close_resolves_a_failure_future", "[backup]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);
    engine.close();

    BackupOptions options;
    options.directory = dir.filePath(QStringLiteral("backups"));
    BackupService backup(engine, options);

    const QFuture<BackupResult> future = backup.backupNow(QStringLiteral("closed-engine"));
    REQUIRE(waitFuture(future, 5000));
    const BackupResult result = future.result();
    CHECK_FALSE(result.ok);
    INFO(result.reason.toStdString());
    CHECK(result.reason.contains(QStringLiteral("not accepting work")));
    CHECK_FALSE(backup.inFlight());
    CHECK(backupFiles(options.directory).isEmpty());
}

TEST_CASE("test_backup_with_the_same_stamp_replaces_the_existing_snapshot", "[backup]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    BackupOptions options;
    options.directory = dir.filePath(QStringLiteral("backups"));
    options.pagesPerStep = 64;
    options.autoRetry = false;
    BackupService backup(engine, options);

    const QFuture<BackupResult> first = backup.backupNow(QStringLiteral("same-stamp"));
    REQUIRE(waitFuture(first));
    const BackupResult firstResult = first.result();
    INFO(firstResult.reason.toStdString());
    REQUIRE(firstResult.ok);

    // QFile::rename refuses an existing destination: without removing it first the second attempt
    // publishes nothing and the snapshot that is on disk is the stale one.
    const QFuture<BackupResult> second = backup.backupNow(QStringLiteral("same-stamp"));
    REQUIRE(waitFuture(second));
    const BackupResult secondResult = second.result();
    INFO(secondResult.reason.toStdString());
    CHECK(secondResult.ok);
    CHECK(secondResult.path == firstResult.path);

    const QStringList files = backupFiles(options.directory);
    REQUIRE(files.size() == 1);
    CHECK(files.first() == QFileInfo(secondResult.path).fileName());
    engine.close();

    StorageError error;
    auto snapshotDb = Database::open(secondResult.path, &error);
    INFO(error.message.toStdString());
    REQUIRE(snapshotDb.has_value());
    const std::optional<StorageError> integrity = snapshotDb->integrityCheck();
    INFO((integrity.has_value() ? integrity->message.toStdString()
                                : std::string{"<integrity ok>"}));
    CHECK(integrity == std::nullopt);
    REQUIRE(snapshotDb->close() == std::nullopt);
}

TEST_CASE("test_maintenance_service_destroyed_with_a_queued_run_does_not_crash", "[backup]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    const qint64 feedId = createFeed(engine, QStringLiteral("k1"));
    fillArticles(engine, feedId, 40);

    BackupOptions options;
    options.directory = dir.filePath(QStringLiteral("backups"));
    options.pagesPerStep = 64;
    options.autoRetry = false;

    auto maintenance = std::make_unique<MaintenanceService>(engine, options);
    MaintenanceOptions run;
    run.nowEpoch = kNow;

    // The run is queued, not started; ~MaintenanceService waits for it before backup_ and the
    // prune schedule die, so the command never reaches a destroyed object.
    const QFuture<MaintenanceReport> future = maintenance->runOnce(run);
    maintenance.reset();

    REQUIRE(waitFuture(future, 30000));
    REQUIRE_FALSE(future.isCanceled());
    CHECK(future.result().backupAttempted);

    // Nothing the run posted may still be queued once the service is gone.
    CHECK(pumpUntilDrained(engine));

    auto probe = engine.submit(StoragePriority::Interactive, [](StorageContext&) { return 7; });
    REQUIRE(waitFuture(probe));
    CHECK(probe.result() == 7);
    engine.close();
}
