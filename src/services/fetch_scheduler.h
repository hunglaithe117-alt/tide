// Decides when each feed is fetched, and what every outcome does to its schedule.
//
// Lives on the thread that created it (the UI thread) and never blocks it: due feeds are read on
// the storage thread, requests run on the network thread, and results come back as queued calls.
#pragma once

#include <QFuture>
#include <QHash>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

#include <functional>

#include "core/types.h"
#include "net/fetch_types.h"
#include "services/feed_ingestor.h"
#include "services/scheduler_stats.h"

namespace tide::net {
class HttpFetcher;
}
namespace tide::platform {
class IPowerAndActivityBridge;
}
namespace tide::storage {
class StorageEngine;
struct FeedFailure;
}

namespace tide::services {

class SettingsStore;

inline constexpr int kSchedulerTickMs = 15'000;
inline constexpr int kMaxFeedsPerBatch = 20;

struct SchedulerOptions {
    std::function<qint64()> now;       // Epoch seconds. Default: the system clock.
    std::function<double()> random01;  // [0, 1). Default: QRandomGenerator.
    // How a feed is fetched. Default: HttpFetcher. Sources that are not one GET replace it.
    std::function<QFuture<net::FetchResult>(const Feed&, net::FetchRequest)> transport;
    // Wi-Fi and DNS need a moment after a wake-up.
    int wakeDelayMs = 5'000;
};

class FetchScheduler : public QObject {
    Q_OBJECT

public:
    // Every argument must outlive the scheduler. `power` may be null.
    FetchScheduler(storage::StorageEngine& engine, net::HttpFetcher& fetcher,
                   const SettingsStore& settings, IFeedIngestor& ingestor,
                   platform::IPowerAndActivityBridge* power, SchedulerOptions options = {},
                   QObject* parent = nullptr);
    ~FetchScheduler() override;

    // Starts the timer and runs the first tick.
    void start();
    // Stops the timer and cancels requests in flight. Their feeds stay due.
    void stop();

    // Fetches these feeds now, ahead of background work. Re-enables a feed that was turned off and
    // ignores one that is already being fetched. Works while the schedule is paused.
    void refresh(const QVector<qint64>& feedIds);
    // Makes every enabled feed due and works through them without waiting for ticks.
    void refreshAll();

    // Drops a request in flight, for example before unsubscribing.
    void cancelFeed(qint64 feedId);

    void setOnline(bool online);

    bool isFetching(qint64 feedId) const { return inFlight_.contains(feedId); }
    SchedulerStats stats() const;

public slots:
    // Dispatches up to kMaxFeedsPerBatch due feeds.
    void tick();

signals:
    void feedStarted(qint64 feedId);
    // `error` is empty on success, and "canceled" work reports ok = false with no error.
    void feedFinished(qint64 feedId, bool ok, const QString& error);
    // `feedId` moved permanently to an address that `existingFeedId` already subscribes to.
    void redirectConflict(qint64 feedId, qint64 existingFeedId);
    void feedDisabled(qint64 feedId, const QString& reason);
    void statsChanged();

private:
    struct InFlight {
        qint64 requestId = 0;
        qint64 startedAt = 0;
        bool canceled = false;
    };

    bool isPaused() const;
    void onWillSleep();
    void resumeAfterDelay();
    void onDueFeeds(const QVector<Feed>& feeds);
    void dispatch(const Feed& feed, net::FetchLane lane);
    void onFetched(const Feed& feed, const net::FetchResult& result);
    void ingest(const Feed& feed, const net::FetchResult& result);
    void onIngested(const Feed& feed, const net::FetchResult& result, const IngestOutcome& outcome);
    void recordNotModified(const Feed& feed, const net::FetchResult& result);
    void recordHttpError(const Feed& feed, const net::FetchResult& result);
    void recordTransient(const Feed& feed, const net::FetchResult& result, const QString& error);
    void recordFailure(const Feed& feed, storage::FeedFailure failure);
    void applyRedirect(const Feed& feed, const net::FetchResult& result);
    void finish(qint64 feedId, bool ok, const QString& error);
    int intervalMinutes(const Feed& feed) const;

    storage::StorageEngine& engine_;
    net::HttpFetcher& fetcher_;
    const SettingsStore& settings_;
    IFeedIngestor& ingestor_;
    platform::IPowerAndActivityBridge* const power_;
    SchedulerOptions options_;

    QTimer tickTimer_;
    QTimer wakeTimer_;
    QHash<qint64, InFlight> inFlight_;  // By feed id.
    bool queryRunning_ = false;
    bool draining_ = false;  // refreshAll(): keep dispatching as requests finish.
    bool sleeping_ = false;
    bool online_ = true;
    int dueNow_ = 0;
    qint64 lastTickAt_ = 0;
};

}  // namespace tide::services
