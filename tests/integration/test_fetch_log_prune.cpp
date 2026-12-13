// 02 §6.2 — fetch_log keeps at most 50 rows per feed and nothing older than 30 days, and the
// nightly maintenance runs that DELETE at most once a day or every 100 fetches (T1.6).
#include <catch2/catch_test_macros.hpp>

#include <QFuture>
#include <QTemporaryDir>
#include <QVector>

#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

#include "storage/database.h"
#include "storage/maintenance_service.h"
#include "storage/migration_runner.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/fetch_log_repository.h"
#include "storage/storage_engine.h"
#include "storage/storage_priority.h"

using tide::storage::Database;
using tide::storage::FeedRepository;
using tide::storage::FetchLogEntry;
using tide::storage::FetchLogPruneSchedule;
using tide::storage::FetchLogRepository;
using tide::storage::FetchLogRow;
using tide::storage::MaintenanceOptions;
using tide::storage::MaintenanceReport;
using tide::storage::MaintenanceService;
using tide::storage::MigrationRunner;
using tide::storage::StorageContext;
using tide::storage::StorageEngine;
using tide::storage::StorageError;
using tide::storage::StoragePriority;

namespace {

constexpr qint64 kNow = 1800000000;
constexpr qint64 kDay = 86400;
constexpr qint64 kCutoff = kNow - 30 * kDay;

std::string detail(const std::optional<StorageError>& error) {
    return error.has_value() ? error->message.toStdString() : std::string{"<no error>"};
}

std::optional<Database> openMigrated(const QTemporaryDir& dir) {
    StorageError error;
    auto db = Database::open(dir.filePath(QStringLiteral("tide.db")), &error);
    if (!db.has_value()) {
        INFO(error.message.toStdString());
        return std::nullopt;
    }
    if (const auto migrated = MigrationRunner(tide::storage::defaultMigrations()).run(*db)) {
        INFO(migrated->message.toStdString());
        return std::nullopt;
    }
    return db;
}

qint64 addFeed(Database& db, const QString& key) {
    FeedRepository feeds(db);
    tide::Feed feed;
    feed.url = QStringLiteral("https://example.test/") + key;
    feed.urlKey = key;
    feed.title = QStringLiteral("Feed %1").arg(key);
    feed.createdAt = kNow;
    feed.updatedAt = kNow;
    qint64 id = 0;
    const auto failure = feeds.insert(feed, &id);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    return id;
}

void logFetch(Database& db, qint64 feedId, qint64 startedAt) {
    FetchLogRepository logs(db);
    FetchLogEntry entry;
    entry.feedId = feedId;
    entry.startedAt = startedAt;
    entry.finishedAt = startedAt + 1;
    entry.httpStatus = 200;
    entry.byteCount = 1024;
    entry.itemCount = 3;
    qint64 id = 0;
    const auto failure = logs.insert(entry, &id);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
}

template <typename T>
bool waitFuture(const QFuture<T>& future, int timeoutMs = 20000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!future.isFinished()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

QString migratedDatabase(const QTemporaryDir& dir) {
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());
    REQUIRE(db->close() == std::nullopt);
    return dir.filePath(QStringLiteral("tide.db"));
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

void logFetches(StorageEngine& engine, qint64 feedId, int count, qint64 firstStartedAt) {
    auto future = engine.submit(StoragePriority::Interactive,
                                [feedId, count, firstStartedAt](StorageContext& context) {
                                    FetchLogRepository logs(context.db);
                                    for (int index = 0; index < count; ++index) {
                                        FetchLogEntry entry;
                                        entry.feedId = feedId;
                                        entry.startedAt = firstStartedAt + index;
                                        entry.finishedAt = entry.startedAt + 1;
                                        entry.httpStatus = 200;
                                        entry.byteCount = 1024;
                                        entry.itemCount = 1;
                                        qint64 id = 0;
                                        if (auto error = logs.insert(entry, &id)) {
                                            throw std::runtime_error(
                                                    error->message.toStdString());
                                        }
                                    }
                                    return count;
                                });
    future.waitForFinished();
    REQUIRE(future.result() == count);
}

int fetchLogRowCount(StorageEngine& engine, qint64 feedId) {
    auto future = engine.submit(StoragePriority::Interactive,
                                [feedId](StorageContext& context) {
                                    FetchLogRepository logs(context.db);
                                    QVector<FetchLogRow> rows;
                                    if (auto error = logs.recent(feedId, 1000, &rows)) {
                                        throw std::runtime_error(error->message.toStdString());
                                    }
                                    return static_cast<int>(rows.size());
                                });
    future.waitForFinished();
    return future.result();
}

MaintenanceReport runMaintenance(StorageEngine& engine, MaintenanceService& maintenance,
                                 qint64 nowEpoch) {
    MaintenanceOptions options;
    options.nowEpoch = nowEpoch;
    options.runBackup = false;
    const QFuture<MaintenanceReport> future = maintenance.runOnce(options);
    REQUIRE(waitFuture(future));
    const MaintenanceReport report = future.result();
    INFO(report.fetchLogError.toStdString());
    INFO(report.maintenanceError.toStdString());
    return report;
}

}  // namespace

TEST_CASE("test_fetch_log_prune_keeps_fifty_per_feed_and_drops_rows_older_than_thirty_days",
          "[fetch_log_prune]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());

    const qint64 first = addFeed(*db, QStringLiteral("k1"));
    const qint64 second = addFeed(*db, QStringLiteral("k2"));
    const qint64 stale = addFeed(*db, QStringLiteral("k3"));

    for (int index = 0; index < 60; ++index) {
        logFetch(*db, first, kNow - 1000 + index);
        logFetch(*db, second, kNow + index);
    }
    // A feed whose rows are all older than the cutoff loses the age-based rows even though it
    // has fewer than 50.
    for (int index = 0; index < 3; ++index) {
        logFetch(*db, stale, kCutoff - 10 * kDay + index);
    }

    FetchLogRepository logs(*db);
    int deleted = 0;
    REQUIRE(logs.prune(kCutoff, 50, &deleted) == std::nullopt);
    CHECK(deleted == 10 + 10 + 3);

    QVector<FetchLogRow> firstRows;
    REQUIRE(logs.recent(first, 1000, &firstRows) == std::nullopt);
    REQUIRE(firstRows.size() == 50);
    // Newest first: the ten oldest rows of each feed are gone.
    CHECK(firstRows.constFirst().startedAt == kNow - 1000 + 59);
    CHECK(firstRows.constLast().startedAt == kNow - 1000 + 10);

    QVector<FetchLogRow> secondRows;
    REQUIRE(logs.recent(second, 1000, &secondRows) == std::nullopt);
    CHECK(secondRows.size() == 50);
    CHECK(secondRows.constLast().startedAt == kNow + 10);

    QVector<FetchLogRow> staleRows;
    REQUIRE(logs.recent(stale, 1000, &staleRows) == std::nullopt);
    CHECK(staleRows.isEmpty());

    // A second pass has nothing left to delete.
    int secondDeleted = 0;
    REQUIRE(logs.prune(kCutoff, 50, &secondDeleted) == std::nullopt);
    CHECK(secondDeleted == 0);
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_fetch_log_prune_schedule_runs_at_most_once_a_day_or_after_one_hundred_fetches",
          "[fetch_log_prune]") {
    FetchLogPruneSchedule schedule;
    CHECK(schedule.fetchesSincePrune() == 0);
    // Nothing has been pruned in this process yet, so the first maintenance pass is due.
    CHECK(schedule.due(kNow));

    schedule.recordPrune(kNow);
    CHECK_FALSE(schedule.due(kNow + 3600));
    CHECK(schedule.due(kNow + 24 * 3600));

    schedule.recordPrune(kNow + 24 * 3600);
    for (int fetch = 0; fetch < 99; ++fetch) {
        schedule.noteFetch();
    }
    CHECK(schedule.fetchesSincePrune() == 99);
    CHECK_FALSE(schedule.due(kNow + 24 * 3600 + 60));
    schedule.noteFetch();
    CHECK(schedule.fetchesSincePrune() == 100);
    CHECK(schedule.due(kNow + 24 * 3600 + 60));

    schedule.recordPrune(kNow + 24 * 3600 + 60);
    CHECK(schedule.fetchesSincePrune() == 0);
    CHECK_FALSE(schedule.due(kNow + 24 * 3600 + 120));
}

TEST_CASE("test_maintenance_prunes_fetch_log_only_when_the_schedule_is_due",
          "[fetch_log_prune]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(detail(started));
    REQUIRE(started == std::nullopt);

    const qint64 feedId = createFeed(engine, QStringLiteral("k1"));
    logFetches(engine, feedId, 60, kNow - 1000);
    REQUIRE(fetchLogRowCount(engine, feedId) == 60);

    MaintenanceService maintenance(engine);

    // First pass: never pruned, so it is due and trims to the newest 50.
    const MaintenanceReport first = runMaintenance(engine, maintenance, kNow);
    CHECK(first.fetchLogOk);
    CHECK(first.fetchLogPruned);
    CHECK(first.fetchLogDeleted == 10);
    CHECK(fetchLogRowCount(engine, feedId) == 50);

    // Five more fetches are far below both thresholds: a second pass in the same minute must
    // not run the DELETE again.
    logFetches(engine, feedId, 5, kNow + 2000);
    REQUIRE(fetchLogRowCount(engine, feedId) == 55);
    const MaintenanceReport second = runMaintenance(engine, maintenance, kNow);
    CHECK_FALSE(second.fetchLogPruned);
    CHECK(fetchLogRowCount(engine, feedId) == 55);

    // The 100th fetch makes it due again regardless of the calendar.
    for (int fetch = 0; fetch < FetchLogPruneSchedule::kFetchThreshold; ++fetch) {
        maintenance.noteFetchCompleted();
    }
    const MaintenanceReport third = runMaintenance(engine, maintenance, kNow);
    CHECK(third.fetchLogPruned);
    CHECK(third.fetchLogDeleted == 5);
    CHECK(fetchLogRowCount(engine, feedId) == 50);
    engine.close();
}
