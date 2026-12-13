// 02 §5.2 — the sidebar's per-feed unread badge, cached in memory and moved by deltas.
//
// The load is one grouped query (ArticleRepository::unreadCounts); after that every ingest,
// mark-read and undo adjusts the affected feeds instead of re-running it. The cache is a value
// with no database handle: its owner is whatever lives as long as the sidebar, and the storage
// thread hands it deltas after a command commits (05 §3.1).
#pragma once

#include <QHash>

#include <QtGlobal>

namespace tide::storage {

class UnreadCountCache {
public:
    // Replaces the whole snapshot, e.g. after the startup load or a retention prune.
    void reset(const QHash<qint64, int>& counts) { counts_ = counts; }

    // One delta for one feed. Clamped at zero: a badge must never show a negative count even if
    // a delta is applied twice (a double-applied read toggle is a visible bug, not a crash).
    void add(qint64 feedId, int delta) {
        const int current = counts_.value(feedId, 0);
        counts_.insert(feedId, current + delta < 0 ? 0 : current + delta);
    }

    void set(qint64 feedId, int count) { counts_.insert(feedId, count < 0 ? 0 : count); }

    // A feed with no unread articles is absent from the snapshot; consumers treat absent as 0.
    int count(qint64 feedId) const { return counts_.value(feedId, 0); }

    qint64 total() const {
        qint64 sum = 0;
        for (auto it = counts_.constBegin(); it != counts_.constEnd(); ++it) {
            sum += it.value();
        }
        return sum;
    }

    const QHash<qint64, int>& counts() const noexcept { return counts_; }

    bool isEmpty() const noexcept { return counts_.isEmpty(); }

private:
    QHash<qint64, int> counts_;
};

}  // namespace tide::storage
