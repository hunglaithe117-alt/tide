#include "services/content_extractor.h"

#include <QDateTime>
#include <QRegularExpression>
#include <QSet>
#include <QStringDecoder>
#include <QThreadPool>
#include <QUrl>

#include <algorithm>
#include <optional>
#include <utility>

#include "core/log.h"
#include "core/readability_extractor.h"
#include "net/http_fetcher.h"
#include "services/future_result.h"
#include "services/settings_store.h"
#include "storage/repositories/article_repository.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

using storage::ArticleRepository;
using storage::ExtractionCandidate;
using storage::StorageContext;
using storage::StoragePriority;

constexpr int kPageTimeoutMs = 15'000;

bool isWebUrl(const QUrl& url) {
    return url.isValid() && !url.host().isEmpty() &&
           (url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https"));
}

// The charset the server names wins, then a byte order mark or the page's own <meta>, then UTF-8.
QString decodePage(const QByteArray& body, const QString& contentType) {
    static const QRegularExpression charset(QStringLiteral("charset\\s*=\\s*[\"']?([\\w.:-]+)"),
                                            QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = charset.match(contentType);
    if (match.hasMatch()) {
        QStringDecoder decoder(match.captured(1).toLatin1().constData());
        if (decoder.isValid()) return decoder.decode(body);
    }
    QStringDecoder decoder = QStringDecoder::decoderForHtml(body);
    return decoder.isValid() ? QString(decoder.decode(body)) : QString::fromUtf8(body);
}

bool isHtml(const QString& contentType) {
    return contentType.isEmpty() ||
           contentType.contains(QLatin1String("html"), Qt::CaseInsensitive) ||
           contentType.startsWith(QLatin1String("text/plain"), Qt::CaseInsensitive);
}

QVector<ExtractionCandidate> loadCandidates(StorageContext& context, const QVector<qint64>& ids) {
    QVector<ExtractionCandidate> candidates;
    if (const auto failure = ArticleRepository(context.db).extractionCandidates(ids, &candidates)) {
        core::Logger::get("db")->error("extraction: {}", failure->message.toStdString());
        candidates.clear();
    }
    return candidates;
}

}  // namespace

struct ContentExtractor::Extracted {
    storage::ExtractionResult result;
    QString error;
};

ContentExtractor::ContentExtractor(storage::StorageEngine& engine, net::HttpFetcher& fetcher,
                                   const SettingsStore& settings, QObject* parent)
    : QObject(parent), engine_(engine), fetcher_(fetcher), settings_(settings), now_([] {
          return QDateTime::currentSecsSinceEpoch();
      }) {}

ContentExtractor::~ContentExtractor() {
    stop();
}

bool ContentExtractor::looksTruncated(int wordCount, const QString& textTail) {
    if (wordCount < storage::kThinArticleWords) return true;
    // "[...]", "[…]", a final ellipsis, "Read more", "Continue reading", with an arrow or so after.
    static const QRegularExpression marker(
        QStringLiteral("(\\[\\s*(\\.\\.\\.|…)\\s*\\]|\\.\\.\\.|…|\\bread more|\\bcontinue reading)"
                       "[\\s\\p{P}\\p{S}]*$"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    return marker.match(textTail).hasMatch();
}

QFuture<ExtractionOutcome> ContentExtractor::extract(qint64 articleId) {
    auto waiter = std::make_shared<QPromise<ExtractionOutcome>>();
    waiter->start();
    const QFuture<ExtractionOutcome> future = waiter->future();
    QVector<Waiter>& waiting = waiters_[articleId];
    waiting.append(waiter);
    // The first caller started the work, or a background extraction is about to finish it.
    if (waiting.size() > 1 || active_.contains(articleId)) return future;

    engine_
        .submit(
            StoragePriority::Interactive,
            [articleId](StorageContext& context) { return loadCandidates(context, {articleId}); })
        .then(this, [this, articleId](QFuture<QVector<ExtractionCandidate>> loaded) {
            onDemandLoaded(articleId,
                           resultOf(loaded, "db").value_or(QVector<ExtractionCandidate>{}));
        });
    return future;
}

void ContentExtractor::onDemandLoaded(qint64 articleId, const QVector<ExtractionCandidate>& found) {
    // A background extraction may have started meanwhile, and stop() answers every waiter.
    if (active_.contains(articleId) || !waiters_.contains(articleId)) return;
    queue_.removeIf([articleId](const Task& task) { return task.articleId == articleId; });

    ExtractionOutcome outcome;
    if (found.isEmpty()) {
        outcome.error = tr("The article is no longer available");
        finish(articleId, outcome);
        return;
    }
    const ExtractionCandidate& article = found.first();
    if (article.status == ExtractStatus::Succeeded) {
        outcome.status = ExtractStatus::Succeeded;
        finish(articleId, outcome);
        return;
    }
    const QUrl url(article.url);
    if (!isWebUrl(url)) {
        outcome.status = ExtractStatus::Failed;
        outcome.error = tr("The article has no web page");
        finish(articleId, outcome);
        return;
    }
    start(Task{article.id, article.url, url.host(), article.wordCount}, false);
}

void ContentExtractor::articlesCommitted(const PostIngestEvent& event) {
    if (event.insertedIds.isEmpty() ||
        !settings_.value(QStringLiteral("reading.auto_extract_truncated")).toBool()) {
        return;
    }
    engine_
        .submit(StoragePriority::Background,
                [ids = event.insertedIds](StorageContext& context) {
                    return loadCandidates(context, ids);
                })
        .then(this, [this](QFuture<QVector<ExtractionCandidate>> loaded) {
            enqueue(resultOf(loaded, "db").value_or(QVector<ExtractionCandidate>{}));
        });
}

void ContentExtractor::enqueue(const QVector<ExtractionCandidate>& candidates) {
    QSet<qint64> queued;
    for (const Task& task : std::as_const(queue_)) queued.insert(task.articleId);
    for (const ExtractionCandidate& article : candidates) {
        const QUrl url(article.url);
        if (article.status != ExtractStatus::NotAttempted || !isWebUrl(url) ||
            !looksTruncated(article.wordCount, article.textTail) || queued.contains(article.id) ||
            active_.contains(article.id)) {
            continue;
        }
        queue_.append(Task{article.id, article.url, url.host(), article.wordCount});
    }
    if (const qsizetype excess = queue_.size() - kMaxQueuedExtractions; excess > 0) {
        queue_.remove(0, excess);
        core::Logger::get("app")->info("extraction queue full, {} articles left to the reader",
                                       excess);
    }
    startQueued();
}

void ContentExtractor::startQueued() {
    while (true) {
        int running = 0;
        QSet<QString> busyHosts;
        for (const Active& active : std::as_const(active_)) {
            if (!active.background) continue;
            ++running;
            busyHosts.insert(active.task.host);
        }
        if (running >= kMaxBackgroundExtractions) return;
        // One page per site at a time, so a slow site cannot hold every slot.
        const auto next = std::find_if(queue_.begin(), queue_.end(), [&](const Task& task) {
            return !busyHosts.contains(task.host);
        });
        if (next == queue_.end()) return;
        const Task task = *next;
        queue_.erase(next);
        if (!active_.contains(task.articleId)) start(task, true);
    }
}

void ContentExtractor::start(const Task& task, bool background) {
    net::FetchRequest request;
    request.requestId = fetcher_.nextRequestId();
    request.lane = background ? net::FetchLane::Background : net::FetchLane::Interactive;
    request.kind = FetchKind::Extraction;
    request.url = QUrl(task.url);
    request.acceptHeader = QStringLiteral("text/html, application/xhtml+xml;q=0.9");
    request.maxBytes = net::kArticleMaxBytes;
    request.hardTimeoutMs = kPageTimeoutMs;
    active_.insert(task.articleId, Active{task, request.requestId, background});
    emit started(task.articleId);

    fetcher_.fetch(std::move(request))
        .then(
            QThreadPool::globalInstance(),
            [words = task.feedWords](const net::FetchResult& page) {
                Extracted extracted;
                if (page.status == net::FetchStatus::Canceled) {
                    extracted.result.status = ExtractStatus::NotAttempted;
                    extracted.error = tr("Canceled");
                    return extracted;
                }
                if (page.status != net::FetchStatus::Ok) {
                    extracted.error =
                        page.status == net::FetchStatus::HttpError
                            ? tr("The site answered with error %1").arg(page.httpStatus)
                            : tr("The page could not be loaded");
                    return extracted;
                }
                if (!isHtml(page.contentType)) {
                    extracted.error = tr("The link does not lead to a web page");
                    return extracted;
                }
                // extract() returns sanitized HTML, by the same sanitizer as feed bodies.
                core::ReadabilityResult readable = core::ReadabilityExtractor::extract(
                    decodePage(*page.body, page.contentType), page.finalUrl);
                if (!readable.ok) {
                    extracted.error = tr("No article text was found on the page");
                    return extracted;
                }
                if (!core::ReadabilityExtractor::isImprovement(readable.content.wordCount, words)) {
                    extracted.result.status = ExtractStatus::Skipped;
                    extracted.error = tr("The page has no more text than the feed");
                    return extracted;
                }
                extracted.result.status = ExtractStatus::Succeeded;
                extracted.result.html = std::move(readable.content.sanitizedHtml);
                extracted.result.text = std::move(readable.content.plainText);
                extracted.result.wordCount = readable.content.wordCount;
                return extracted;
            })
        .then(this, [this, articleId = task.articleId,
                     requestId = active_.value(task.articleId).requestId](QFuture<Extracted> done) {
            // stop() has answered already, and the article may have been started again since.
            if (active_.value(articleId).requestId != requestId) return;
            Extracted failed;
            failed.error = tr("The page could not be read");
            save(articleId, resultOf(done, "app").value_or(failed));
        });
}

void ContentExtractor::save(qint64 articleId, const Extracted& extracted) {
    ExtractionOutcome outcome{extracted.result.status, extracted.error};
    if (outcome.status == ExtractStatus::NotAttempted) {
        finish(articleId, outcome);
        return;
    }
    const StoragePriority priority =
        waiters_.contains(articleId) ? StoragePriority::Interactive : StoragePriority::Background;
    storage::ExtractionResult result = extracted.result;
    result.extractedAt = now_();
    engine_
        .submit(priority,
                [articleId, result = std::move(result)](StorageContext& context) {
                    const auto failure =
                        ArticleRepository(context.db).saveExtraction(articleId, result);
                    if (failure) {
                        core::Logger::get("db")->error("extraction: {}",
                                                       failure->message.toStdString());
                        return false;
                    }
                    context.deltas.updated({articleId});
                    return true;
                })
        .then(this, [this, articleId, outcome](QFuture<bool> saved) {
            if (resultOf(saved, "db").value_or(false)) {
                finish(articleId, outcome);
            } else {
                finish(articleId, ExtractionOutcome{ExtractStatus::NotAttempted,
                                                    tr("The article could not be saved")});
            }
        });
}

void ContentExtractor::finish(qint64 articleId, const ExtractionOutcome& outcome) {
    active_.remove(articleId);
    const QVector<Waiter> waiting = waiters_.take(articleId);
    emit finished(articleId, outcome.status);
    for (const Waiter& waiter : waiting) {
        waiter->addResult(outcome);
        waiter->finish();
    }
    startQueued();
}

void ContentExtractor::stop() {
    queue_.clear();
    const QHash<qint64, Active> running = std::exchange(active_, {});
    for (const Active& active : running) fetcher_.cancel(active.requestId);
    const QHash<qint64, QVector<Waiter>> waiting = std::exchange(waiters_, {});
    for (const QVector<Waiter>& waiters : waiting) {
        for (const Waiter& waiter : waiters) {
            waiter->addResult(ExtractionOutcome{ExtractStatus::NotAttempted, tr("Canceled")});
            waiter->finish();
        }
    }
}

}  // namespace tide::services
