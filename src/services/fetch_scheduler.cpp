#include "services/fetch_scheduler.h"

#include <QDateTime>
#include <QRandomGenerator>

#include <algorithm>
#include <exception>
#include <utility>

#include "core/log.h"
#include "core/schedule_math.h"
#include "core/url.h"
#include "net/http_fetcher.h"
#include "platform/interfaces/power_bridge.h"
#include "services/settings_store.h"
#include "storage/repositories/feed_repository.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

using net::FetchLane;
using net::FetchResult;
using net::FetchStatus;
using storage::FeedFailure;
using storage::FeedRepository;
using storage::StorageContext;
using storage::StoragePriority;

constexpr int kDueQueryLimit = 32;
constexpr qint64 kIdleSecondsBeforePause = 600;
// The wait after a 429 that names no Retry-After.
constexpr qint64 kUnnamedRateLimitSeconds = 15 * 60;

const QString kFeedAccept = QStringLiteral(
        "application/atom+xml, application/rss+xml, application/feed+json, application/xml;q=0.9, "
        "application/json;q=0.8, text/xml;q=0.8, */*;q=0.1");

// The value of a finished future, or nullopt when it was canceled or its command threw. Without
// this a feed whose storage command failed would stay "in flight" for ever.
template <typename T>
std::optional<T> resultOf(QFuture<T>& future) {
    if (future.isCanceled() && future.resultCount() == 0) {
        // Rethrows a stored exception; a plain cancellation returns normally.
        try {
            future.waitForFinished();
        } catch (const std::exception& error) {
            core::Logger::get("sched")->error("command failed: {}", error.what());
        }
        return std::nullopt;
    }
    return future.resultCount() > 0 ? std::optional<T>(future.result()) : std::nullopt;
}

void logStorageError(const std::optional<storage::StorageError>& error) {
    if (error) core::Logger::get("sched")->error("storage: {}", error->message.toStdString());
}

}  // namespace

FetchScheduler::FetchScheduler(storage::StorageEngine& engine, net::HttpFetcher& fetcher,
                               const SettingsStore& settings, IFeedIngestor& ingestor,
                               platform::IPowerAndActivityBridge* power, SchedulerOptions options,
                               QObject* parent)
    : QObject(parent),
      engine_(engine),
      fetcher_(fetcher),
      settings_(settings),
      ingestor_(ingestor),
      power_(power),
      options_(std::move(options)) {
    if (!options_.now) options_.now = [] { return QDateTime::currentSecsSinceEpoch(); };
    if (!options_.random01) {
        options_.random01 = [] { return QRandomGenerator::global()->generateDouble(); };
    }
    if (!options_.transport) {
        options_.transport = [this](const Feed&, net::FetchRequest request) {
            return fetcher_.fetch(std::move(request));
        };
    }

    tickTimer_.setInterval(kSchedulerTickMs);
    connect(&tickTimer_, &QTimer::timeout, this, &FetchScheduler::tick);
    wakeTimer_.setSingleShot(true);
    wakeTimer_.setInterval(options_.wakeDelayMs);
    connect(&wakeTimer_, &QTimer::timeout, this, &FetchScheduler::tick);

    if (power_ != nullptr) {
        connect(power_, &platform::IPowerAndActivityBridge::willSleep, this,
                &FetchScheduler::onWillSleep);
        connect(power_, &platform::IPowerAndActivityBridge::didWake, this, [this] {
            sleeping_ = false;
            resumeAfterDelay();
        });
        connect(power_, &platform::IPowerAndActivityBridge::screenLockChanged, this,
                [this](bool locked) {
                    if (!locked) resumeAfterDelay();
                    emit statsChanged();
                });
    }
}

FetchScheduler::~FetchScheduler() {
    stop();
}

void FetchScheduler::start() {
    tickTimer_.start();
    tick();
}

void FetchScheduler::stop() {
    tickTimer_.stop();
    wakeTimer_.stop();
    draining_ = false;
    const QList<qint64> feedIds = inFlight_.keys();
    for (const qint64 feedId : feedIds) cancelFeed(feedId);
}

bool FetchScheduler::isPaused() const {
    if (sleeping_ || !online_ || wakeTimer_.isActive()) return true;
    if (power_ == nullptr) return false;
    if (power_->isSystemSleeping()) return true;
    return settings_.value(QStringLiteral("polling.pause_on_lock_idle")).toBool()
           && power_->isScreenLocked() && power_->userIdleSeconds() >= kIdleSecondsBeforePause;
}

void FetchScheduler::onWillSleep() {
    sleeping_ = true;
    wakeTimer_.stop();
    // Left running, these requests would fail on wake-up and count against their feeds.
    const QList<qint64> feedIds = inFlight_.keys();
    for (const qint64 feedId : feedIds) cancelFeed(feedId);
    emit statsChanged();
}

void FetchScheduler::resumeAfterDelay() {
    if (sleeping_ || !tickTimer_.isActive()) return;
    wakeTimer_.start();
    // Restarted, so the next batch follows the wake-up batch by a full interval.
    tickTimer_.start();
}

void FetchScheduler::setOnline(bool online) {
    if (online_ == online) return;
    online_ = online;
    if (online) resumeAfterDelay();
    emit statsChanged();
}

SchedulerStats FetchScheduler::stats() const {
    return SchedulerStats{dueNow_, static_cast<int>(inFlight_.size()), isPaused(), lastTickAt_};
}

void FetchScheduler::tick() {
    lastTickAt_ = options_.now();
    if (queryRunning_ || isPaused() || inFlight_.size() >= kMaxFeedsPerBatch) return;
    queryRunning_ = true;
    // Feeds in flight are still due in the database, so the page has to be wide enough to hold
    // them as well.
    const int limit = kDueQueryLimit + static_cast<int>(inFlight_.size());
    engine_.submit(StoragePriority::Background,
                   [now = lastTickAt_, limit](StorageContext& context) {
                       QVector<Feed> feeds;
                       logStorageError(FeedRepository(context.db).due(now, limit, &feeds));
                       return feeds;
                   })
            .then(this, [this](QFuture<QVector<Feed>> future) {
                queryRunning_ = false;
                onDueFeeds(resultOf(future).value_or(QVector<Feed>{}));
            });
}

void FetchScheduler::onDueFeeds(const QVector<Feed>& feeds) {
    dueNow_ = 0;
    // The state can change while the query runs.
    if (!isPaused()) {
        for (const Feed& feed : feeds) {
            if (inFlight_.contains(feed.id)) continue;
            ++dueNow_;
            if (inFlight_.size() < kMaxFeedsPerBatch) dispatch(feed, FetchLane::Background);
        }
    }
    if (dueNow_ == 0) draining_ = false;
    emit statsChanged();
}

void FetchScheduler::refresh(const QVector<qint64>& feedIds) {
    QVector<qint64> wanted;
    for (const qint64 feedId : feedIds) {
        if (!inFlight_.contains(feedId)) wanted.append(feedId);
    }
    if (wanted.isEmpty()) return;
    engine_.submit(StoragePriority::Interactive,
                   [wanted, now = options_.now()](StorageContext& context) {
                       FeedRepository repository(context.db);
                       QVector<Feed> feeds;
                       for (const qint64 feedId : wanted) {
                           Feed feed;
                           bool found = false;
                           logStorageError(repository.resetForManualRefresh(feedId, now));
                           logStorageError(repository.get(feedId, &feed, &found));
                           if (found) feeds.append(feed);
                       }
                       context.deltas.feedsChanged();
                       return feeds;
                   })
            .then(this, [this](QFuture<QVector<Feed>> future) {
                for (const Feed& feed : resultOf(future).value_or(QVector<Feed>{})) {
                    if (!inFlight_.contains(feed.id)) dispatch(feed, FetchLane::Interactive);
                }
                emit statsChanged();
            });
}

void FetchScheduler::refreshAll() {
    draining_ = true;
    engine_.submit(StoragePriority::Interactive,
                   [now = options_.now()](StorageContext& context) {
                       logStorageError(FeedRepository(context.db).markAllDue(now));
                       return true;
                   })
            .then(this, [this](QFuture<bool>) { tick(); });
}

void FetchScheduler::cancelFeed(qint64 feedId) {
    const auto it = inFlight_.find(feedId);
    if (it == inFlight_.end()) return;
    it->canceled = true;
    fetcher_.cancel(it->requestId);
}

void FetchScheduler::dispatch(const Feed& feed, FetchLane lane) {
    InFlight entry;
    entry.requestId = fetcher_.nextRequestId();
    entry.startedAt = options_.now();
    inFlight_.insert(feed.id, entry);

    net::FetchRequest request;
    request.requestId = entry.requestId;
    request.lane = lane;
    request.kind = FetchKind::Feed;
    request.url = QUrl(feed.url);
    request.etag = feed.etag;
    request.lastModified = feed.lastModified;
    request.acceptHeader = kFeedAccept;
    emit feedStarted(feed.id);
    options_.transport(feed, std::move(request))
            .then(this, [this, feed](QFuture<FetchResult> future) {
                if (const auto result = resultOf(future)) {
                    onFetched(feed, *result);
                } else {
                    finish(feed.id, false, QString());
                }
            });
}

void FetchScheduler::onFetched(const Feed& feed, const FetchResult& result) {
    if (inFlight_.value(feed.id).canceled) {
        finish(feed.id, false, QString());
        return;
    }
    switch (result.status) {
        case FetchStatus::Ok: ingest(feed, result); return;
        case FetchStatus::NotModified: recordNotModified(feed, result); return;
        case FetchStatus::HttpError: recordHttpError(feed, result); return;
        case FetchStatus::NetworkError:
        case FetchStatus::Timeout:
            if (!online_) {
                // The Mac lost its connection; that says nothing about the feed.
                finish(feed.id, false, QString());
                return;
            }
            recordTransient(feed, result, result.errorMessage);
            return;
        case FetchStatus::TooLarge:
        case FetchStatus::TooManyRedirects:
        case FetchStatus::BlockedUrl: recordTransient(feed, result, result.errorMessage); return;
        case FetchStatus::Canceled: finish(feed.id, false, QString()); return;
    }
}

int FetchScheduler::intervalMinutes(const Feed& feed) const {
    return core::effectiveIntervalMinutes(
            feed.pollIntervalMinutes,
            settings_.value(QStringLiteral("polling.default_interval_min")).toInt(),
            feed.ttlMinutes);
}

void FetchScheduler::ingest(const Feed& feed, const FetchResult& result) {
    IngestJob job;
    job.feed = feed;
    job.response = result;
    job.startedAt = inFlight_.value(feed.id).startedAt;
    job.finishedAt = options_.now();
    job.nextFetchAt = [now = job.finishedAt, poll = feed.pollIntervalMinutes,
                       fallback = settings_.value(QStringLiteral("polling.default_interval_min"))
                                          .toInt(),
                       random = options_.random01()](std::optional<int> ttlMinutes) {
        return core::nextFetchAfterSuccess(
                now, core::effectiveIntervalMinutes(poll, fallback, ttlMinutes), random);
    };
    ingestor_.ingest(std::move(job)).then(this, [this, feed, result](QFuture<IngestOutcome> future) {
        IngestOutcome failed;
        failed.error = QStringLiteral("The feed could not be saved");
        onIngested(feed, result, resultOf(future).value_or(failed));
    });
}

void FetchScheduler::onIngested(const Feed& feed, const FetchResult& result,
                                const IngestOutcome& outcome) {
    if (inFlight_.value(feed.id).canceled) {
        finish(feed.id, false, QString());
        return;
    }
    if (!outcome.ok) {
        recordTransient(feed, result, outcome.error);
        return;
    }
    // Only now: an address that serves something other than a feed must not replace a working one.
    applyRedirect(feed, result);
    finish(feed.id, true, QString());
}

void FetchScheduler::applyRedirect(const Feed& feed, const FetchResult& result) {
    if (!result.permanentRedirect) return;
    const QString url = result.finalUrl.toString(QUrl::FullyEncoded | QUrl::RemoveFragment);
    const QString urlKey = core::canonicalUrlKey(url);
    if (urlKey.isEmpty() || urlKey == feed.urlKey) return;
    engine_.submit(StoragePriority::Background,
                   [feedId = feed.id, url, urlKey, now = options_.now()](StorageContext& context) {
                       qint64 conflictId = 0;
                       logStorageError(FeedRepository(context.db)
                                               .applyPermanentRedirect(feedId, url, urlKey, now,
                                                                       &conflictId));
                       if (conflictId == 0) context.deltas.feedsChanged();
                       return conflictId;
                   })
            .then(this, [this, feedId = feed.id](QFuture<qint64> future) {
                const qint64 conflictId = resultOf(future).value_or(0);
                if (conflictId != 0) emit redirectConflict(feedId, conflictId);
            });
}

void FetchScheduler::recordNotModified(const Feed& feed, const FetchResult& result) {
    applyRedirect(feed, result);
    const qint64 now = options_.now();
    const qint64 next =
            core::nextFetchAfterSuccess(now, intervalMinutes(feed), options_.random01());
    engine_.submit(StoragePriority::Background,
                   [feedId = feed.id, hadErrors = feed.errorCount > 0, now, next,
                    started = inFlight_.value(feed.id).startedAt](StorageContext& context) {
                       logStorageError(FeedRepository(context.db)
                                               .recordNotModified(feedId, started, now, next));
                       if (hadErrors) context.deltas.feedsChanged();
                       return true;
                   })
            .then(this, [this, feedId = feed.id](QFuture<bool> future) {
                finish(feedId, resultOf(future).has_value(), QString());
            });
}

void FetchScheduler::recordHttpError(const Feed& feed, const FetchResult& result) {
    const int status = result.httpStatus;
    const qint64 now = options_.now();
    // A mailbox has no HTTP status worth showing; the adapter's message says what to do.
    const QString error = feed.sourceKind == SourceKind::Imap && !result.errorMessage.isEmpty()
                              ? result.errorMessage
                              : QStringLiteral("HTTP %1").arg(status);

    if (status == 429 || (status == 503 && result.retryAfterSeconds)) {
        // The server is healthy and asked for patience, so this is no strike.
        FeedFailure failure;
        failure.countsAsStrike = false;
        failure.error = error;
        failure.httpStatus = status;
        failure.byteCount = result.bytesRead;
        const qint64 wait =
                result.retryAfterSeconds
                        ? core::clampRetryAfter(*result.retryAfterSeconds)
                        : std::max(kUnnamedRateLimitSeconds, qint64{intervalMinutes(feed)} * 60);
        failure.nextFetchAt = now + wait;
        recordFailure(feed, std::move(failure));
        return;
    }
    const bool isClientError = status >= 400 && status < 500 && status != 408;
    if (!isClientError) {
        recordTransient(feed, result, error);
        return;
    }
    FeedFailure failure;
    failure.isClientError = true;
    failure.disableNow = status == 410;
    failure.error = status == 410 ? QStringLiteral("HTTP 410 Gone") : error;
    failure.httpStatus = status;
    failure.byteCount = result.bytesRead;
    const double random = options_.random01();
    // A feed polled hourly should not be retried faster because it answers 404.
    failure.nextFetchAt =
            std::max(core::nextFetchAfterFailure(now, feed.errorCount + 1, random),
                     core::nextFetchAfterSuccess(now, intervalMinutes(feed), random));
    recordFailure(feed, std::move(failure));
}

void FetchScheduler::recordTransient(const Feed& feed, const FetchResult& result,
                                     const QString& error) {
    FeedFailure failure;
    failure.error = error;
    failure.httpStatus = result.httpStatus;
    failure.byteCount = result.bytesRead;
    failure.nextFetchAt = core::nextFetchAfterFailure(options_.now(), feed.errorCount + 1,
                                                      options_.random01());
    recordFailure(feed, std::move(failure));
}

void FetchScheduler::recordFailure(const Feed& feed, FeedFailure failure) {
    failure.startedAt = inFlight_.value(feed.id).startedAt;
    failure.finishedAt = options_.now();
    const QString error = failure.error;
    engine_.submit(StoragePriority::Background,
                   [feedId = feed.id, failure = std::move(failure)](StorageContext& context) {
                       bool disabled = false;
                       logStorageError(FeedRepository(context.db)
                                               .recordFailure(feedId, failure, &disabled));
                       context.deltas.feedsChanged();
                       return disabled;
                   })
            .then(this, [this, feedId = feed.id, error](QFuture<bool> future) {
                if (resultOf(future).value_or(false)) emit feedDisabled(feedId, error);
                finish(feedId, false, error);
            });
}

void FetchScheduler::finish(qint64 feedId, bool ok, const QString& error) {
    inFlight_.remove(feedId);
    emit feedFinished(feedId, ok, error);
    emit statsChanged();
    if (draining_) tick();
}

}  // namespace tide::services
