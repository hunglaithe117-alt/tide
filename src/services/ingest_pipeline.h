// Turns a downloaded feed into stored articles.
//
// Lives on the UI thread. Parsing, sanitizing and rule evaluation run on a private thread pool, the
// database work is one storage command, and everything that follows a successful commit (icons,
// notifications, extraction) happens back on the UI thread.
#pragma once

#include <QFuture>
#include <QHash>
#include <QObject>
#include <QPromise>
#include <QString>
#include <QThreadPool>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>

#include "core/rule_engine.h"
#include "core/types.h"
#include "services/feed_ingestor.h"
#include "services/post_ingest_sink.h"
#include "storage/database.h"

namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

class FaviconService;

// A feed that a source adapter has already parsed.
struct ParsedIngestJob {
    IngestJob job;  // `response.body` is not read.
    ParsedFeed parsed;
    std::optional<QString> sourceConfigJson;  // Stored with the articles when set.
};

class IngestPipeline : public QObject, public IFeedIngestor {
    Q_OBJECT

public:
    // Queues a delivery of one article to the webhook target `targetKey`. Runs on the storage
    // thread inside the ingest transaction, so it must not open one itself.
    using WebhookEnqueuer = std::function<std::optional<storage::StorageError>(
        storage::Database& db, const QString& targetKey, qint64 articleId, qint64 now)>;

    // `engine` and `favicons` must outlive the pipeline. `favicons` may be null. Without an
    // `enqueuer`, webhook actions are logged and dropped.
    IngestPipeline(storage::StorageEngine& engine, FaviconService* favicons,
                   WebhookEnqueuer enqueuer = {}, QObject* parent = nullptr);
    ~IngestPipeline() override;

    // The sinks are called in the order they were added. Remove a sink before destroying it.
    void addSink(IPostIngestSink* sink);
    void removeSink(IPostIngestSink* sink);

    // Finishes after the sinks have been called. Canceled when the engine or the pipeline goes
    // away first; the articles are then either stored completely or not at all.
    QFuture<IngestOutcome> ingest(IngestJob job) override;
    QFuture<IngestOutcome> ingestParsed(ParsedIngestJob job);

    // Applies a rule's outcome to articles that are already stored, for rules that are decided
    // after ingest. All changes are one transaction. Sinks receive lateRuleNotification(), never a
    // second articlesCommitted(). Returns the ids that still existed, or nothing at all when the
    // database refused and no change was made.
    QFuture<std::optional<QVector<qint64>>> applyRuleOutcome(const QVector<qint64>& articleIds,
                                              const core::RuleOutcome& outcome);

signals:
    // How many of a feed's new articles each rule matched, for the rule editor and diagnostics.
    void rulesMatched(qint64 feedId, const QHash<qint64, int>& articlesByRule);
    void ruleSlow(qint64 ruleId, qint64 elapsedMs);
    // A fetch's transaction has committed, whether or not it brought anything new.
    void committed(qint64 feedId);
    // A committed transaction queued webhook deliveries; the outbox should send them now.
    void webhooksQueued();

private:
    struct Prepared;
    struct Stored;
    using Promise = std::shared_ptr<QPromise<IngestOutcome>>;

    QFuture<IngestOutcome> start(ParsedIngestJob job, bool needsParsing);
    void store(const std::shared_ptr<Prepared>& prepared, const Promise& promise);
    void afterCommit(const Prepared& prepared, const Stored& stored);

    storage::StorageEngine& engine_;
    FaviconService* const favicons_;
    const WebhookEnqueuer enqueuer_;
    QVector<IPostIngestSink*> sinks_;
    QThreadPool pool_;
};

}  // namespace tide::services
