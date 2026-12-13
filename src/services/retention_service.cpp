#include "services/retention_service.h"

#include <QDateTime>
#include <QHash>
#include <QPromise>

#include <algorithm>
#include <memory>
#include <utility>

#include <spdlog/spdlog.h>

#include "services/settings_store.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/transaction.h"

namespace tide::services {
namespace {

using tide::storage::ArticleRepository;
using tide::storage::FeedRepository;
using tide::storage::FeedRetentionLimit;
using tide::storage::RetentionFeedCounts;
using tide::storage::StorageContext;
using tide::storage::StorageEngine;
using tide::storage::StorageError;
using tide::storage::StoragePriority;
using tide::storage::Transaction;

struct FeedPlan {
    qint64 feedId = 0;
    int remaining = 0;
};

struct RunState {
    std::unique_ptr<QPromise<RetentionReport>> promise;
    QFuture<RetentionReport> future;
    RetentionPolicy policy;
    qint64 protectCutoff = 0;
    QVector<FeedPlan> plans;
    qsizetype planIndex = 0;
    bool globalPhase = false;
    int globalRemaining = 0;
    RetentionReport report;
    bool finished = false;
    StorageEngine* engine = nullptr;
};

void finishRun(const std::shared_ptr<RunState>& state, const QString& error) {
    if (state->finished) {
        return;
    }
    state->finished = true;
    state->report.error = error;
    if (!error.isEmpty()) {
        spdlog::warn("retention stopped: {}", error.toStdString());
    } else {
        spdlog::info("retention pruned {} rows in {} batches",
                     state->report.totalDeleted(), state->report.batches);
    }
    state->promise->addResult(state->report);
    state->promise->finish();
}

int candidatesFor(const RetentionFeedCounts& counts, int limit) {
    // 02 §6.1 / D-014 — the limit counts every surviving row, protected rows included. When the
    // protected rows alone exceed it, nothing may be deleted; otherwise the target is exactly
    // `total - limit` rows.
    if (limit <= 0 || counts.protectedRows > limit) {
        return 0;
    }
    return std::max(0, counts.totalRows - limit);
}

std::optional<StorageError> loadFeedLimits(StorageContext& context,
                                           QHash<qint64, std::optional<int>>* out) {
    FeedRepository feeds(context.db);
    QVector<FeedRetentionLimit> limits;
    if (auto failure = feeds.retentionLimits(&limits)) {
        return failure;
    }
    for (const FeedRetentionLimit& limit : limits) {
        out->insert(limit.feedId, limit.limit);
    }
    return std::nullopt;
}

void postNextBatch(const std::shared_ptr<RunState>& state);

void startGlobalPhase(const std::shared_ptr<RunState>& state, StorageContext& context) {
    state->globalPhase = true;
    if (state->policy.globalMax <= 0) {
        finishRun(state, {});
        return;
    }
    ArticleRepository articles(context.db);
    QVector<RetentionFeedCounts> counts;
    if (auto failure = articles.retentionFeedCounts(state->protectCutoff, &counts)) {
        finishRun(state, failure->message);
        return;
    }
    qint64 total = 0;
    qint64 protectedRows = 0;
    for (const RetentionFeedCounts& feed : counts) {
        total += feed.totalRows;
        protectedRows += feed.protectedRows;
    }
    if (total <= state->policy.globalMax || protectedRows > state->policy.globalMax) {
        // Under the cap, or the protected rows alone already exceed it: deleting anything else
        // could not bring the database under the cap without touching a protected row.
        finishRun(state, {});
        return;
    }
    state->globalRemaining = static_cast<int>(total - state->policy.globalMax);
    postNextBatch(state);
}

void runOneBatch(const std::shared_ptr<RunState>& state, StorageContext& context) {
    if (state->finished) {
        return;
    }

    if (!state->globalPhase) {
        while (state->planIndex < state->plans.size() &&
               state->plans.at(state->planIndex).remaining <= 0) {
            ++state->planIndex;
        }
        if (state->planIndex >= state->plans.size()) {
            startGlobalPhase(state, context);
            return;
        }
        FeedPlan& plan = state->plans[state->planIndex];
        const int batch = std::min(kRetentionBatchSize, plan.remaining);

        Transaction transaction(context.db, "retention per-feed batch");
        if (auto failure = transaction.failure()) {
            finishRun(state, failure->message);
            return;
        }
        ArticleRepository articles(context.db);
        QVector<qint64> ids;
        if (auto failure =
                    articles.retentionCandidates(plan.feedId, state->protectCutoff, batch, &ids)) {
            finishRun(state, failure->message);
            return;
        }
        QVector<qint64> removed;
        if (!ids.isEmpty()) {
            if (auto failure =
                        articles.retentionDelete(ids, state->protectCutoff, &removed)) {
                finishRun(state, failure->message);
                return;
            }
        }
        if (auto failure = transaction.commit()) {
            finishRun(state, failure->message);
            return;
        }

        // Recorded after COMMIT; the engine turns this into one articlesRemoved(ids) for the
        // batch (T1.4 / 05 §3.1).
        if (!removed.isEmpty()) {
            context.deltas.removed(removed);
            state->report.deletedPerFeed += static_cast<int>(removed.size());
            ++state->report.batches;
            plan.remaining -= static_cast<int>(removed.size());
        }
        // A short batch means the feed had no more deletable rows; a full one means come back.
        if (ids.size() < batch || removed.isEmpty() || plan.remaining <= 0) {
            ++state->planIndex;
        }
        postNextBatch(state);
        return;
    }

    const int batch = std::min(kRetentionBatchSize, state->globalRemaining);
    if (batch <= 0) {
        finishRun(state, {});
        return;
    }
    Transaction transaction(context.db, "retention global batch");
    if (auto failure = transaction.failure()) {
        finishRun(state, failure->message);
        return;
    }
    ArticleRepository articles(context.db);
    QVector<qint64> ids;
    if (auto failure = articles.globalRetentionCandidates(state->protectCutoff, batch, &ids)) {
        finishRun(state, failure->message);
        return;
    }
    QVector<qint64> removed;
    if (!ids.isEmpty()) {
        if (auto failure = articles.retentionDelete(ids, state->protectCutoff, &removed)) {
            finishRun(state, failure->message);
            return;
        }
    }
    if (auto failure = transaction.commit()) {
        finishRun(state, failure->message);
        return;
    }
    if (!removed.isEmpty()) {
        context.deltas.removed(removed);
        state->report.deletedGlobal += static_cast<int>(removed.size());
        ++state->report.batches;
        state->globalRemaining -= static_cast<int>(removed.size());
    }
    if (ids.size() < batch || removed.isEmpty() || state->globalRemaining <= 0) {
        finishRun(state, {});
        return;
    }
    postNextBatch(state);
}

void postNextBatch(const std::shared_ptr<RunState>& state) {
    const bool queued = state->engine->postAfter(
            StoragePriority::Background, std::chrono::milliseconds{0},
            [state](StorageContext& context) { runOneBatch(state, context); });
    if (!queued) {
        // The engine is closing or never started. Nothing will run this batch, so the caller's
        // future has to be resolved here or it stays pending forever.
        finishRun(state, QStringLiteral("storage engine is not accepting work"));
    }
}

void planRun(const std::shared_ptr<RunState>& state, StorageContext& context) {
    QHash<qint64, std::optional<int>> overrides;
    if (auto failure = loadFeedLimits(context, &overrides)) {
        finishRun(state, failure->message);
        return;
    }

    ArticleRepository articles(context.db);
    QVector<RetentionFeedCounts> counts;
    if (auto failure = articles.retentionFeedCounts(state->protectCutoff, &counts)) {
        finishRun(state, failure->message);
        return;
    }

    for (const RetentionFeedCounts& feed : counts) {
        const auto override = overrides.constFind(feed.feedId);
        const int limit = override != overrides.constEnd() && override.value().has_value()
                                  ? override.value().value()
                                  : state->policy.perFeedDefault;
        if (limit <= 0) {
            ++state->report.feedsSkipped;
            continue;
        }
        if (feed.protectedRows > limit) {
            // D-014 — protected rows alone exceed the limit: delete nothing rather than delete
            // unprotected rows and still leave the feed over its limit.
            ++state->report.feedsSkipped;
            continue;
        }
        const int candidates = candidatesFor(feed, limit);
        if (candidates <= 0) {
            continue;
        }
        state->plans.append(FeedPlan{feed.feedId, candidates});
        ++state->report.feedsPruned;
    }

    if (state->plans.isEmpty()) {
        startGlobalPhase(state, context);
        return;
    }
    postNextBatch(state);
}

RetentionPolicy resolveNow(RetentionPolicy policy) {
    if (policy.nowEpoch == 0) {
        policy.nowEpoch = QDateTime::currentSecsSinceEpoch();
    }
    policy.protectUnreadDays = std::max(0, policy.protectUnreadDays);
    return policy;
}

qint64 protectCutoffFor(const RetentionPolicy& policy) {
    return policy.nowEpoch - static_cast<qint64>(policy.protectUnreadDays) * 86400;
}

}  // namespace

RetentionService::RetentionService(StorageEngine& engine) : engine_(engine) {}

RetentionService::~RetentionService() = default;

RetentionPolicy RetentionService::policyFromSettings(const SettingsStore& settings,
                                                     qint64 nowEpoch) {
    RetentionPolicy policy;
    policy.nowEpoch = nowEpoch;
    const QVariant perFeed = settings.value(QStringLiteral("retention.per_feed_default"));
    if (perFeed.isValid()) {
        policy.perFeedDefault = perFeed.toInt();
    }
    const QVariant globalMax = settings.value(QStringLiteral("retention.global_max"));
    if (globalMax.isValid()) {
        policy.globalMax = globalMax.toInt();
    }
    const QVariant protectDays = settings.value(QStringLiteral("retention.protect_unread_days"));
    if (protectDays.isValid()) {
        policy.protectUnreadDays = protectDays.toInt();
    }
    return policy;
}

QFuture<RetentionPreview> RetentionService::dryRun(RetentionPolicy policy) {
    policy = resolveNow(policy);
    return engine_.submit(StoragePriority::Interactive, [policy](StorageContext& context) {
        RetentionPreview preview;
        QHash<qint64, std::optional<int>> overrides;
        if (auto failure = loadFeedLimits(context, &overrides)) {
            preview.error = failure->message;
            return preview;
        }
        ArticleRepository articles(context.db);
        QVector<RetentionFeedCounts> counts;
        if (auto failure = articles.retentionFeedCounts(protectCutoffFor(policy), &counts)) {
            preview.error = failure->message;
            return preview;
        }
        qint64 survivingRows = 0;
        qint64 protectedRows = 0;
        for (const RetentionFeedCounts& feed : counts) {
            const auto override = overrides.constFind(feed.feedId);
            const int limit = override != overrides.constEnd() && override.value().has_value()
                                      ? override.value().value()
                                      : policy.perFeedDefault;
            const int candidates = candidatesFor(feed, limit);
            preview.feeds.append(RetentionCandidate{feed.feedId, candidates});
            // run() prunes per feed first and queries again for the global pass, so the global
            // cap only sees the rows the per-feed pass left behind. Summing raw totals here
            // would count the per-feed candidates twice and promise a larger number than the
            // run then deletes (02 §6.1).
            survivingRows += std::max<qint64>(0, feed.totalRows - candidates);
            protectedRows += feed.protectedRows;
        }
        // The per-feed preview alone would hide the global cap, which is the second thing the
        // preferences "what will be pruned" panel has to show (02 §6.1).
        if (policy.globalMax > 0 && survivingRows > policy.globalMax &&
            protectedRows <= policy.globalMax) {
            preview.globalCandidateCount = static_cast<int>(survivingRows - policy.globalMax);
        }
        return preview;
    });
}

QFuture<RetentionReport> RetentionService::run(RetentionPolicy policy) {
    policy = resolveNow(policy);

    auto state = std::make_shared<RunState>();
    state->promise = std::make_unique<QPromise<RetentionReport>>();
    state->promise->start();
    state->future = state->promise->future();
    state->policy = policy;
    state->protectCutoff = protectCutoffFor(policy);
    state->engine = &engine_;

    const QFuture<RetentionReport> future = state->future;
    const bool queued = engine_.postAfter(
            StoragePriority::Background, std::chrono::milliseconds{0},
            [state](StorageContext& context) { planRun(state, context); });
    if (!queued) {
        // A refused post destroys the command, and with it the only reference to the work. The
        // run future is completed with the refusal instead of hanging until close().
        finishRun(state, QStringLiteral("storage engine is not accepting work"));
    }
    return future;
}

}  // namespace tide::services
