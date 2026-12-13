// Article retention: per-feed and global caps with the 02 §6.1 protection rules (T1.6).
//
// Retention deletes user data, so the two "never delete" rules are not an optimization knob:
// a starred row survives regardless of age, and an unread row fetched inside the protection
// window survives even when its published_at is years old. D-014 fixes the limit semantics —
// the per-feed limit counts every surviving row of the feed, protected rows included — so a
// feed whose starred rows alone exceed the limit is not pruned at all.
//
// Execution is one Background command per batch of kRetentionBatchSize rows, each in its own
// transaction. The engine emits articlesRemoved(ids) after each committed batch (T1.4's delta
// contract), which is what lets the list model patch a 450-row prune as three bounded removals
// instead of one blocking delete.
#pragma once

#include <QFuture>
#include <QString>
#include <QVector>

#include "storage/storage_engine.h"

namespace tide::services {

class SettingsStore;

// 02 §6.1 / D-014 — 200 rows per committed retention batch.
inline constexpr int kRetentionBatchSize = 200;

// The live retention configuration, resolved from SettingsStore by the caller (or from the
// schema defaults in a test). `nowEpoch` 0 means "the clock at run() time"; tests pin it so the
// 30-day window is exact.
struct RetentionPolicy {
    int perFeedDefault = 500;   // retention.per_feed_default; 0 = unlimited.
    int globalMax = 200000;     // retention.global_max; 0 = unlimited.
    int protectUnreadDays = 30; // retention.protect_unread_days.
    qint64 nowEpoch = 0;
};

// One dry-run row: the feed and the rows retention would delete there, after the protection
// rules and the D-014 protected-rows-count-too rule. Nothing is deleted by a dry run.
struct RetentionCandidate {
    qint64 feedId = 0;
    int candidateCount = 0;
};

struct RetentionPreview {
    QVector<RetentionCandidate> feeds;
    // Rows the global cap would delete *after* the per-feed pass (D-014 counting). 0 when
    // retention.global_max is unlimited or already satisfied.
    int globalCandidateCount = 0;
    QString error;  // Empty on success; the future still completes on a query failure.
};

struct RetentionReport {
    int deletedPerFeed = 0;
    int deletedGlobal = 0;
    int batches = 0;
    int feedsSkipped = 0;  // limit 0, or protected rows already at/over the limit.
    int feedsPruned = 0;
    QString error;

    int totalDeleted() const noexcept { return deletedPerFeed + deletedGlobal; }
};

class RetentionService {
public:
    // Lives on the caller's thread; `engine` must be started and must outlive the service and
    // every future it hands out.
    explicit RetentionService(tide::storage::StorageEngine& engine);
    ~RetentionService();

    RetentionService(const RetentionService&) = delete;
    RetentionService& operator=(const RetentionService&) = delete;

    // The preferences "what will be pruned" preview. Runs one Interactive read; no writes.
    QFuture<RetentionPreview> dryRun(RetentionPolicy policy);

    // The prune itself. Per-feed limits first, then the global cap, both in Background batches.
    QFuture<RetentionReport> run(RetentionPolicy policy);

    // retention.per_feed_default / retention.global_max / retention.protect_unread_days.
    static RetentionPolicy policyFromSettings(const SettingsStore& settings, qint64 nowEpoch = 0);

private:
    tide::storage::StorageEngine& engine_;
};

}  // namespace tide::services
