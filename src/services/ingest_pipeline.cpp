#include "services/ingest_pipeline.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QPromise>
#include <QSet>
#include <QThread>
#include <QUrl>
#include <QtConcurrent>

#include <algorithm>
#include <utility>

#include "core/feed_parser.h"
#include "core/hash.h"
#include "core/html_sanitizer.h"
#include "core/log.h"
#include "services/favicon_service.h"
#include "services/future_result.h"
#include "services/sources/source_parser.h"
#include "storage/repositories/ingest.h"
#include "storage/repositories/rule_repository.h"
#include "storage/repositories/transaction.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

using core::RuleOutcome;
using storage::IngestArticle;
using storage::RuleActions;
using storage::StorageContext;
using storage::StorageError;
using storage::StoragePriority;

constexpr int kMaxParseThreads = 4;
const QString kSaveError = QStringLiteral("The feed could not be saved");

// Read once per fetch, not per article.
struct RuleInputs {
    QVector<core::RuleDefinition> rules;
    QSet<qint64> ancestorFolders;
    bool ok = false;
};

RuleInputs loadRules(StorageContext& context, qint64 feedId) {
    RuleInputs inputs;
    storage::RuleRepository repository(context.db);
    auto failure = repository.enabled(&inputs.rules);
    if (!failure && !inputs.rules.isEmpty()) {
        failure = repository.ancestorFolders(feedId, &inputs.ancestorFolders);
    }
    if (failure) {
        core::Logger::get("db")->error("rules: {}", failure->message.toStdString());
    }
    inputs.ok = !failure;
    return inputs;
}

QVector<core::CompiledRule> compile(const QVector<core::RuleDefinition>& definitions) {
    QVector<core::CompiledRule> rules;
    rules.reserve(definitions.size());
    for (const core::RuleDefinition& definition : definitions) {
        if (core::usesAiMatch(definition.matchJson)) continue;  // AiRules runs these afterwards.
        const core::RuleCompileResult result = core::RuleCompiler::compile(definition);
        if (result.ok()) {
            rules.append(*result.rule);
        } else {
            core::Logger::get("app")->warn("rule {} skipped: {}", definition.id,
                                           result.error.toString().toStdString());
        }
    }
    return rules;
}

RuleActions rowActions(const RuleOutcome& outcome) {
    RuleActions actions;
    actions.markRead = outcome.markRead;
    actions.star = outcome.star;
    actions.hide = outcome.hide;
    actions.tags = QStringList(outcome.tagsToAdd.begin(), outcome.tagsToAdd.end());
    actions.tags.sort();  // A set has no order; tags should be created in the same one every time.
    return actions;
}

QUrl baseUrl(const ParsedItem& item, const ParsedFeed& feed, const QUrl& fallback) {
    if (item.url.isValid() && !item.url.isEmpty()) return item.url;
    if (feed.siteUrl.isValid() && !feed.siteUrl.isEmpty()) return feed.siteUrl;
    return fallback;
}

IngestArticle toArticle(const ParsedItem& item, const core::SanitizeResult& content) {
    IngestArticle article;
    article.guid = item.guid;
    article.url = item.url.toString(QUrl::FullyEncoded);
    article.title = item.title;
    article.author = item.author;
    article.summary = item.summary.isEmpty() ? content.excerpt : item.summary;
    article.contentHtml = content.sanitizedHtml;
    article.contentText = content.plainText;
    article.wordCount = content.wordCount;
    // Without any text the title alone would group unrelated posts ("Photo of the day"), so the
    // link takes the body's place.
    article.hash = core::articleDuplicateHash(
        item.title, content.plainText.trimmed().isEmpty()
                        ? (article.url.isEmpty() ? item.guid : article.url)
                        : content.plainText);
    article.publishedAt = item.hasParsedDate ? item.publishedAt : 0;
    article.enclosures = item.enclosures;
    return article;
}

}  // namespace

struct IngestPipeline::Prepared {
    Feed feed;  // With the icon and site the new body names.
    bool feedLooksDifferent = false;
    QString error;
    storage::IngestRequest request;
    QVector<RuleOutcome> outcomes;  // Same order as request.items.
    QVector<QPair<qint64, qint64>> slowRules;
};

struct IngestPipeline::Stored {
    bool ok = false;
    IngestDelta delta;
    QVector<storage::InsertedArticle> inserted;
};

IngestPipeline::IngestPipeline(storage::StorageEngine& engine, FaviconService* favicons,
                               WebhookEnqueuer enqueuer, QObject* parent)
    : QObject(parent), engine_(engine), favicons_(favicons), enqueuer_(std::move(enqueuer)) {
    // One thread stays free for the UI. A private pool, because a slow rule may hold its thread
    // for seconds and must not starve the icons and pictures on the global pool.
    pool_.setMaxThreadCount(std::clamp(QThread::idealThreadCount() - 1, 1, kMaxParseThreads));
}

IngestPipeline::~IngestPipeline() {
    pool_.clear();
    pool_.waitForDone();
}

void IngestPipeline::addSink(IPostIngestSink* sink) {
    if (sink != nullptr && !sinks_.contains(sink)) sinks_.append(sink);
}

void IngestPipeline::removeSink(IPostIngestSink* sink) {
    sinks_.removeAll(sink);
}

QFuture<IngestOutcome> IngestPipeline::ingest(IngestJob job) {
    ParsedIngestJob wrapped;
    wrapped.job = std::move(job);
    return start(std::move(wrapped), true);
}

QFuture<IngestOutcome> IngestPipeline::ingestParsed(ParsedIngestJob job) {
    return start(std::move(job), false);
}

// The order of work for one fetch:
//   1. read the enabled rules (storage thread)
//   2. parse, sanitize, hash, evaluate rules, one item after another (pool)
//   3. one transaction (storage thread): articles, rule actions, feed tags, enclosures, webhook
//      queue rows, feed metadata, fetch log
//   4. after COMMIT only (UI thread): sinks, which notify and extract, then the feed's icon
// Dates are already clamped by the parser. Rules see only new articles, so editing a post never
// repeats an action.
QFuture<IngestOutcome> IngestPipeline::start(ParsedIngestJob job, bool needsParsing) {
    auto promise = std::make_shared<QPromise<IngestOutcome>>();
    promise->start();
    QFuture<IngestOutcome> outcome = promise->future();
    const auto finish = [promise](bool ok, const QString& error) {
        promise->addResult(IngestOutcome{ok, error});
        promise->finish();
    };

    const auto prepare = [needsParsing](const ParsedIngestJob& input, const RuleInputs& inputs) {
        Q_ASSERT(QThread::currentThread() != QCoreApplication::instance()->thread());
        const IngestJob& source = input.job;
        const net::FetchResult& response = source.response;
        auto prepared = std::make_shared<Prepared>();
        prepared->feed = source.feed;

        ParsedFeed parsed = input.parsed;
        std::optional<QString> updatedConfigJson = input.sourceConfigJson;
        if (needsParsing) {
            ParsedSource result = parseSource(source.feed, response, source.finishedAt);
            if (!result.ok()) {
                prepared->error = result.error;
                return prepared;
            }
            parsed = std::move(result.feed);
            if (result.updatedConfigJson) {
                updatedConfigJson = std::move(result.updatedConfigJson);
            }
        }

        const QVector<core::CompiledRule> rules = compile(inputs.rules);
        core::RuleEvaluationContext context;
        context.feedId = source.feed.id;
        context.ancestorFolderIds = inputs.ancestorFolders;
        context.feedUrlHost = QUrl(source.feed.url).host();
        const auto onSlowRule = [&prepared](qint64 ruleId, qint64 elapsedMs) {
            prepared->slowRules.append({ruleId, elapsedMs});
        };

        storage::IngestRequest& request = prepared->request;
        request.feedId = source.feed.id;
        request.fetchedAt = source.finishedAt;
        request.sourceConfigJson = std::move(updatedConfigJson);
        request.items.reserve(parsed.items.size());
        prepared->outcomes.reserve(parsed.items.size());
        // The parser puts the newest first. Oldest first makes ids rise with the date, which keeps
        // the list in the feed's order when dates are equal or missing.
        for (auto item = parsed.items.crbegin(); item != parsed.items.crend(); ++item) {
            // Plain-text summaries go through the sanitizer too, so there is one kind of body.
            const core::SanitizeResult content = core::HtmlSanitizer::sanitize(
                item->html.isEmpty() ? item->summary.toHtmlEscaped() : item->html,
                baseUrl(*item, parsed, response.finalUrl));
            RuleOutcome outcome;
            if (!rules.isEmpty()) {
                outcome = core::RuleEngine::evaluate(*item, {content.plainText, content.wordCount},
                                                     context, rules, onSlowRule);
            }
            IngestArticle article = toArticle(*item, content);
            article.actions = rowActions(outcome);
            request.items.append(std::move(article));
            prepared->outcomes.append(std::move(outcome));
        }

        storage::FeedMetadata& metadata = request.metadata;
        metadata.etag = response.etag;
        metadata.lastModified = response.lastModified;
        metadata.title = parsed.title;
        metadata.siteUrl = parsed.siteUrl.toString(QUrl::FullyEncoded);
        metadata.description = parsed.description;
        metadata.iconUrl = parsed.iconUrl.toString(QUrl::FullyEncoded);
        metadata.ttlMinutes = parsed.ttlMinutes;
        metadata.nextFetchAt = source.nextFetchAt ? source.nextFetchAt(parsed.ttlMinutes) : 0;

        request.fetchLog.startedAt = source.startedAt;
        request.fetchLog.finishedAt = source.finishedAt;
        request.fetchLog.httpStatus = response.httpStatus;
        request.fetchLog.byteCount = response.bytesRead;

        Feed& feed = prepared->feed;
        const auto refresh = [&prepared](QString& stored, const QString& now) {
            if (now.isEmpty() || now == stored) return;
            stored = now;
            prepared->feedLooksDifferent = true;
        };
        refresh(feed.title, metadata.title);
        refresh(feed.siteUrl, metadata.siteUrl);
        refresh(feed.description, metadata.description);
        refresh(feed.iconUrl, metadata.iconUrl);
        if (feed.errorCount > 0 || feed.lastSuccessAt == 0) prepared->feedLooksDifferent = true;
        return prepared;
    };

    engine_
        .submit(StoragePriority::Background,
                [feedId = job.job.feed.id](StorageContext& context) {
                    return loadRules(context, feedId);
                })
        .then(this,
              [this, promise, finish, prepare, job = std::move(job)](QFuture<RuleInputs> future) {
                  const std::optional<RuleInputs> inputs = resultOf(future, "db");
                  if (!inputs) return;  // The engine is closing; dropping the promise cancels.
                  if (!inputs->ok) {
                      finish(false, kSaveError);
                      return;
                  }
                  QtConcurrent::run(&pool_, [prepare, job, inputs] {
                      return prepare(job, *inputs);
                  }).then(this, [this, promise, finish](QFuture<std::shared_ptr<Prepared>> done) {
                      const auto prepared = resultOf(done, "app");
                      if (!prepared) {
                          finish(false, QStringLiteral("The feed could not be read"));
                      } else if (!(*prepared)->error.isEmpty()) {
                          finish(false, (*prepared)->error);
                      } else {
                          store(*prepared, promise);
                      }
                  });
              });
    return outcome;
}

void IngestPipeline::store(const std::shared_ptr<Prepared>& prepared, const Promise& promise) {
    engine_
        .submit(
            StoragePriority::Background,
            [prepared, enqueuer = enqueuer_](StorageContext& context) {
                storage::IngestRequest& request = prepared->request;
                // The back catalogue of a new subscription is not sent anywhere.
                if (prepared->feed.lastSuccessAt != 0) {
                    request.onInserted = [&prepared, &enqueuer, &request](
                                             storage::Database& db, qint64 articleId,
                                             qsizetype item) -> std::optional<StorageError> {
                        for (const QString& key : prepared->outcomes.at(item).webhookTargetKeys) {
                            if (!enqueuer) {
                                core::Logger::get("app")->warn("webhook action dropped: no outbox");
                                return std::nullopt;
                            }
                            if (auto failure = enqueuer(db, key, articleId, request.fetchedAt)) {
                                return failure;
                            }
                        }
                        return std::nullopt;
                    };
                }
                Stored stored;
                storage::IngestTransaction transaction(context.db);
                const auto failure = transaction.ingest(request, &stored.delta, &stored.inserted);
                request.onInserted = {};
                if (failure) {
                    core::Logger::get("db")->error("ingest of feed {}: {}", request.feedId,
                                                   failure->message.toStdString());
                    return stored;
                }
                stored.ok = true;
                context.deltas.inserted(stored.delta.insertedIds);
                context.deltas.updated(stored.delta.updatedIds);
                if (prepared->feedLooksDifferent || transaction.createdTags()) {
                    context.deltas.feedsChanged();
                }
                return stored;
            })
        .then(this, [this, prepared, promise](QFuture<Stored> future) {
            const std::optional<Stored> stored = resultOf(future, "db");
            if (!stored) return;
            if (stored->ok) afterCommit(*prepared, *stored);
            promise->addResult(IngestOutcome{stored->ok, stored->ok ? QString() : kSaveError});
            promise->finish();
        });
}

void IngestPipeline::afterCommit(const Prepared& prepared, const Stored& stored) {
    for (const auto& [ruleId, elapsedMs] : prepared.slowRules) emit ruleSlow(ruleId, elapsedMs);

    PostIngestEvent event;
    event.feedId = prepared.feed.id;
    event.firstImport = prepared.feed.lastSuccessAt == 0;
    event.insertedIds = stored.delta.insertedIds;
    event.updatedIds = stored.delta.updatedIds;
    QHash<qint64, int> articlesByRule;
    bool queuedWebhooks = false;
    for (const storage::InsertedArticle& article : stored.inserted) {
        const RuleOutcome& outcome = prepared.outcomes.at(article.item);
        if (outcome.notify) event.ruleNotifyIds.append(article.id);
        // The same condition as in store(): a new subscription sends nothing.
        if (!event.firstImport && enqueuer_ && !outcome.webhookTargetKeys.isEmpty()) {
            queuedWebhooks = true;
        }
        for (const qint64 ruleId : outcome.matchedRuleIds) ++articlesByRule[ruleId];
    }
    if (!articlesByRule.isEmpty()) emit rulesMatched(event.feedId, articlesByRule);
    if (queuedWebhooks) emit webhooksQueued();

    if (!event.insertedIds.isEmpty() || !event.updatedIds.isEmpty()) {
        const QVector<IPostIngestSink*> sinks = sinks_;  // A sink may remove itself.
        for (IPostIngestSink* sink : sinks) {
            if (sinks_.contains(sink)) sink->articlesCommitted(event);
        }
    }
    if (favicons_ != nullptr) favicons_->refreshIfDue(prepared.feed);
    emit committed(event.feedId);
}

QFuture<std::optional<QVector<qint64>>> IngestPipeline::applyRuleOutcome(const QVector<qint64>& articleIds,
                                                          const RuleOutcome& outcome) {
    return engine_
        .submit(StoragePriority::Background,
                [articleIds, outcome, enqueuer = enqueuer_](
                        StorageContext& context) -> std::optional<QVector<qint64>> {
                    const qint64 now = QDateTime::currentSecsSinceEpoch();
                    const RuleActions actions = rowActions(outcome);
                    QVector<qint64> applied;
                    bool createdTags = false;
                    const auto failure = [&]() -> std::optional<StorageError> {
                        storage::Transaction transaction(context.db, "late rule actions");
                        if (auto error = transaction.failure()) return error;
                        storage::RuleActionWriter writer(context.db);
                        for (const qint64 id : articleIds) {
                            bool exists = false;
                            if (auto error = writer.apply(id, actions, now, &exists)) {
                                return error;
                            }
                            if (!exists || applied.contains(id)) continue;
                            applied.append(id);
                            if (!enqueuer) continue;
                            for (const QString& key : outcome.webhookTargetKeys) {
                                if (auto error = enqueuer(context.db, key, id, now)) {
                                    return error;
                                }
                            }
                        }
                        createdTags = writer.createdTags();
                        return transaction.commit();
                    }();
                    if (failure) {
                        core::Logger::get("db")->error("late rule actions: {}",
                                                       failure->message.toStdString());
                        return std::nullopt;
                    }
                    if (!actions.isEmpty()) context.deltas.updated(applied);
                    if (createdTags) context.deltas.feedsChanged();
                    return applied;
                })
        .then(this,
              [this, notify = outcome.notify,
               webhooks = enqueuer_ && !outcome.webhookTargetKeys.isEmpty()](
                  const std::optional<QVector<qint64>>& applied) {
            if (webhooks && applied && !applied->isEmpty()) emit webhooksQueued();
            if (notify && applied && !applied->isEmpty()) {
                const QVector<IPostIngestSink*> sinks = sinks_;
                for (IPostIngestSink* sink : sinks) {
                    if (sinks_.contains(sink)) sink->lateRuleNotification(*applied);
                }
            }
            return applied;
        });
}

}  // namespace tide::services
