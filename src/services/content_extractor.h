// Fetches the web page of an article whose feed carries only a teaser, and stores the article text
// found there next to the feed's own.
//
// Lives on the UI thread. As an ingest sink it works through new teasers in the background; the
// reader asks for single articles, which go ahead of that queue.
#pragma once

#include <QFuture>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPromise>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>

#include "core/types.h"
#include "services/post_ingest_sink.h"

namespace tide::net {
class HttpFetcher;
struct FetchResult;
}  // namespace tide::net
namespace tide::storage {
class StorageEngine;
struct ExtractionCandidate;
}  // namespace tide::storage

namespace tide::services {

class SettingsStore;

inline constexpr int kMaxBackgroundExtractions = 2;
// A first import can bring hundreds of teasers. Past this many the oldest wait for the reader.
inline constexpr int kMaxQueuedExtractions = 300;

struct ExtractionOutcome {
    // Skipped: the page had no more text than the feed. NotAttempted: canceled, or no such article.
    ExtractStatus status = ExtractStatus::NotAttempted;
    QString error;  // For the user, unless status is Succeeded.
};

class ContentExtractor : public QObject, public IPostIngestSink {
    Q_OBJECT

public:
    // Every reference must outlive the extractor.
    ContentExtractor(storage::StorageEngine& engine, net::HttpFetcher& fetcher,
                     const SettingsStore& settings, QObject* parent = nullptr);
    ~ContentExtractor() override;

    // Whether a feed's text looks like a teaser: short, or cut off with a marker.
    static bool looksTruncated(int wordCount, const QString& textTail);

    // Full text for the article on screen. Joins an extraction that is already running, answers at
    // once when the text is stored, and tries again after an earlier failure.
    QFuture<ExtractionOutcome> extract(qint64 articleId);

    // Queues the new articles that look truncated, when `reading.auto_extract_truncated` is on.
    // Articles that were tried before are left alone.
    void articlesCommitted(const PostIngestEvent& event) override;

    // Drops the queue and cancels running requests. Canceled articles count as not attempted.
    void stop();

    bool isExtracting(qint64 articleId) const { return active_.contains(articleId); }
    int queuedCount() const { return static_cast<int>(queue_.size()); }

    // Replaces the clock, for tests.
    void setClock(std::function<qint64()> now) { now_ = std::move(now); }

signals:
    void started(qint64 articleId);
    // After the result is stored. The reader reloads the article when `status` is Succeeded.
    void finished(qint64 articleId, tide::ExtractStatus status);

private:
    using Waiter = std::shared_ptr<QPromise<ExtractionOutcome>>;

    struct Task {
        qint64 articleId = 0;
        QString url;
        QString host;
        int feedWords = 0;
    };
    struct Active {
        Task task;
        qint64 requestId = 0;
        bool background = false;
    };
    struct Extracted;

    void onDemandLoaded(qint64 articleId, const QVector<storage::ExtractionCandidate>& found);
    void enqueue(const QVector<storage::ExtractionCandidate>& candidates);
    void startQueued();
    void start(const Task& task, bool background);
    void save(qint64 articleId, const Extracted& extracted);
    void finish(qint64 articleId, const ExtractionOutcome& outcome);

    storage::StorageEngine& engine_;
    net::HttpFetcher& fetcher_;
    const SettingsStore& settings_;
    std::function<qint64()> now_;
    QList<Task> queue_;  // Oldest first.
    QHash<qint64, Active> active_;
    QHash<qint64, QVector<Waiter>> waiters_;
};

}  // namespace tide::services
