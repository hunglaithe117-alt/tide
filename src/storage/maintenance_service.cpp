#include "storage/maintenance_service.h"

#include <QDateTime>
#include <QPromise>

#include <algorithm>
#include <memory>
#include <utility>

#include <spdlog/spdlog.h>

#include "storage/repositories/fetch_log_repository.h"
#include "storage/repositories/statement.h"

namespace tide::storage {
namespace {

using tide::storage::FetchLogRepository;
using tide::storage::Statement;

constexpr char kFtsIntegrityCheck[] =
        "INSERT INTO article_fts(article_fts) VALUES('integrity-check');";
constexpr char kFtsRebuild[] = "INSERT INTO article_fts(article_fts) VALUES('rebuild');";

// One statement that must finish without an error; PRAGMA statements that report a row are
// stepped exactly once, which is enough for the maintenance pragmas.
std::optional<StorageError> execMaintenance(Database& db, const char* sql, const char* context) {
    Statement statement(db, sql, context);
    if (auto failure = statement.failure()) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

struct RunState {
    std::unique_ptr<QPromise<MaintenanceReport>> promise;
    QFuture<MaintenanceReport> future;
    MaintenanceReport report;
    bool finished = false;
};

void finishRun(const std::shared_ptr<RunState>& state) {
    if (state->finished) {
        return;
    }
    state->finished = true;
    state->promise->addResult(state->report);
    state->promise->finish();
}

MaintenanceOptions resolveNow(MaintenanceOptions options) {
    if (options.nowEpoch == 0) {
        options.nowEpoch = QDateTime::currentSecsSinceEpoch();
    }
    options.fetchLogKeepPerFeed = std::max(0, options.fetchLogKeepPerFeed);
    return options;
}

void runSequence(const std::shared_ptr<RunState>& state, MaintenanceOptions options,
                 StorageContext& context, BackupService& backup,
                 FetchLogPruneSchedule& fetchLogSchedule) {
    MaintenanceReport& report = state->report;

    // 02 §6.3 step 1 — integrity-check the external-content FTS index; a failed check leaves
    // the index and the article table disagreeing, so the recovery is a full rebuild.
    if (auto failure = execMaintenance(context.db, kFtsIntegrityCheck, "FTS integrity check")) {
        report.ftsOk = false;
        report.ftsError = failure->message;
        spdlog::critical("maintenance: article_fts integrity-check failed: {}; rebuilding",
                         failure->message.toStdString());
        if (auto rebuild = execMaintenance(context.db, kFtsRebuild, "FTS rebuild")) {
            report.ftsError += QStringLiteral("; rebuild failed: ") + rebuild->message;
            spdlog::critical("maintenance: article_fts rebuild failed: {}",
                             rebuild->message.toStdString());
        } else {
            report.ftsRebuilt = true;
            spdlog::warn("maintenance: article_fts rebuilt");
        }
    }

    // 02 §6.3 step 2 — vacuum before the backup (D-008): incremental_vacuum cannot reclaim pages
    // while the backup's read transaction is live, and both must finish before rotation.
    if (auto failure = execMaintenance(context.db, "PRAGMA incremental_vacuum(200);",
                                       "incremental vacuum")) {
        report.vacuumOk = false;
        report.maintenanceError = failure->message;
        spdlog::warn("maintenance: incremental_vacuum failed: {}",
                     failure->message.toStdString());
    } else {
        report.vacuumOk = true;
    }

    if (auto failure = execMaintenance(context.db, "PRAGMA optimize;", "pragma optimize")) {
        report.optimizeOk = false;
        if (report.maintenanceError.isEmpty()) {
            report.maintenanceError = failure->message;
        }
        spdlog::warn("maintenance: pragma optimize failed: {}", failure->message.toStdString());
    } else {
        report.optimizeOk = true;
    }

    // 02 §6.2 — at most once a day or after 100 fetches. `forceFetchLogPrune` is the explicit
    // "prune now" path; it still records the prune so the automatic schedule stays honest.
    if (options.forceFetchLogPrune || fetchLogSchedule.due(options.nowEpoch)) {
        const qint64 cutoff = options.fetchLogCutoffEpoch != 0
                                      ? options.fetchLogCutoffEpoch
                                      : options.nowEpoch - 30 * 86400;
        FetchLogRepository fetchLog(context.db);
        int deleted = 0;
        if (auto failure = fetchLog.prune(cutoff, options.fetchLogKeepPerFeed, &deleted)) {
            report.fetchLogOk = false;
            report.fetchLogError = failure->message;
            spdlog::warn("maintenance: fetch_log prune failed: {}",
                         failure->message.toStdString());
        } else {
            report.fetchLogPruned = true;
            report.fetchLogDeleted = deleted;
            fetchLogSchedule.recordPrune(options.nowEpoch);
            spdlog::info("maintenance: pruned {} fetch_log rows", deleted);
        }
    }

    if (options.runBackup) {
        report.backupAttempted = true;
        backup.backupNow(QString(), [state](const BackupResult& result) {
            state->report.backupOk = result.ok;
            state->report.backupPath = result.path;
            state->report.backupError = result.reason;
            if (!result.ok) {
                spdlog::warn("maintenance: backup step failed: {}",
                             result.reason.toStdString());
            }
            finishRun(state);
        });
        return;
    }
    finishRun(state);
}

}  // namespace

void FetchLogPruneSchedule::noteFetch() noexcept {
    fetchesSincePrune_.fetch_add(1, std::memory_order_relaxed);
}

bool FetchLogPruneSchedule::due(qint64 nowEpoch) const noexcept {
    if (fetchesSincePrune_.load(std::memory_order_relaxed) >= kFetchThreshold) {
        return true;
    }
    const qint64 lastPrune = lastPruneEpoch_.load(std::memory_order_relaxed);
    return lastPrune == 0 || nowEpoch - lastPrune >= kIntervalSeconds;
}

void FetchLogPruneSchedule::recordPrune(qint64 nowEpoch) noexcept {
    lastPruneEpoch_.store(nowEpoch, std::memory_order_relaxed);
    fetchesSincePrune_.store(0, std::memory_order_relaxed);
}

int FetchLogPruneSchedule::fetchesSincePrune() const noexcept {
    return fetchesSincePrune_.load(std::memory_order_relaxed);
}

bool MaintenanceReport::ok() const noexcept {
    return (ftsOk || ftsRebuilt) && vacuumOk && optimizeOk && fetchLogOk &&
           (!backupAttempted || backupOk);
}

MaintenanceService::MaintenanceService(StorageEngine& engine, BackupOptions backupOptions)
    : engine_(engine), backup_(engine, std::move(backupOptions)) {}

MaintenanceService::~MaintenanceService() {
    // The queued command reaches into backup_ and fetchLogSchedule_; waiting here is what makes
    // those members outlive it. Runs that the engine refused are already finished (canceled), so
    // the wait is immediate for them.
    for (QFuture<MaintenanceReport>& run : runs_) {
        run.waitForFinished();
    }
}

void MaintenanceService::noteFetchCompleted() {
    fetchLogSchedule_.noteFetch();
}

QFuture<MaintenanceReport> MaintenanceService::runOnce(MaintenanceOptions options) {
    options = resolveNow(options);

    auto state = std::make_shared<RunState>();
    state->promise = std::make_unique<QPromise<MaintenanceReport>>();
    state->promise->start();
    state->future = state->promise->future();
    const QFuture<MaintenanceReport> future = state->future;

    // The queued command names the members it needs instead of capturing `this`: the destructor
    // waits for this run, so those pointers cannot outlive the objects behind them.
    BackupService* const backup = &backup_;
    FetchLogPruneSchedule* const fetchLogSchedule = &fetchLogSchedule_;
    engine_.submit(StoragePriority::Background,
                   [state, options, backup, fetchLogSchedule](StorageContext& context) {
                       runSequence(state, options, context, *backup, *fetchLogSchedule);
                   });
    // Only an in-flight run needs its future kept: the destructor's wait is about the queued
    // command reaching into backup_ and fetchLogSchedule_, and a finished run can no longer do
    // that. Pruning here keeps the vector bounded over the life of the process.
    erase_if(runs_, [](const QFuture<MaintenanceReport>& run) { return run.isFinished(); });
    runs_.append(future);
    return future;
}

}  // namespace tide::storage
