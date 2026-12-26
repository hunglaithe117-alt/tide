#include "services/ai_service.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QPromise>
#include <QRegularExpression>
#include <QThreadPool>
#include <QtConcurrent>

#include <optional>
#include <utility>

#include "core/log.h"
#include "platform/interfaces/keychain_bridge.h"
#include "services/local_endpoint.h"
#include "services/settings_store.h"
#include "storage/repositories/article_ai_repository.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

using storage::AiArticleSource;
using storage::ArticleAiRepository;
using storage::StorageContext;
using storage::StoragePriority;

constexpr int kRequestTimeoutMs = 5 * 60 * 1000;
constexpr qint64 kReplyMaxBytes = 2LL * 1024 * 1024;
constexpr qsizetype kProviderMessageChars = 200;
constexpr int kSelectorAttempts = 2;
// One hit is usually the container around the list.
constexpr int kMinSelectorItems = 2;

QString apiKeyName() { return QStringLiteral("ai.api_key"); }

AiResult failure(AiStatus status, const QString& message) {
    AiResult result;
    result.status = status;
    result.message = message;
    return result;
}

// Empty when the command failed or was dropped at shutdown.
template <typename T>
std::optional<T> resultOf(QFuture<T>& future) {
    if (future.resultCount() > 0) return future.result();
    try {
        future.waitForFinished();
    } catch (const std::exception& error) {
        core::Logger::get("ai")->error("command failed: {}", error.what());
    }
    return std::nullopt;
}

void logStorageError(const std::optional<storage::StorageError>& error) {
    if (error) core::Logger::get("ai")->error("storage: {}", error->message.toStdString());
}

// Servers answer errors as {"error": {"message": …}}, {"error": "…"}, {"message": …} or text.
QString providerMessage(const QByteArray& body, const QString& secret) {
    QString text;
    const QJsonDocument document = QJsonDocument::fromJson(body);
    if (document.isObject()) {
        const QJsonValue error = document.object().value(QStringLiteral("error"));
        text = error.isObject() ? error.toObject().value(QStringLiteral("message")).toString()
                                : error.toString();
        if (text.isEmpty()) text = document.object().value(QStringLiteral("message")).toString();
    } else if (!body.trimmed().startsWith('<')) {
        text = QString::fromUtf8(body.left(4 * kProviderMessageChars));
    }
    if (!secret.isEmpty()) text.replace(secret, QStringLiteral("***"));
    return clipText(text.simplified(), kProviderMessageChars);
}

// `content` is a string, or a list of parts on some servers.
std::optional<QString> replyText(const QByteArray& body, bool* cutOff) {
    const QJsonObject choice = QJsonDocument::fromJson(body)
                                   .object()
                                   .value(QStringLiteral("choices"))
                                   .toArray()
                                   .at(0)
                                   .toObject();
    const QJsonValue content =
        choice.value(QStringLiteral("message")).toObject().value(QStringLiteral("content"));
    *cutOff = choice.value(QStringLiteral("finish_reason")).toString() == QLatin1String("length");
    QString text = content.toString();
    const QJsonArray parts = content.toArray();
    for (const QJsonValue& part : parts) {
        text += part.toObject().value(QStringLiteral("text")).toString();
    }
    text = cleanReply(text);
    if (text.isEmpty()) return std::nullopt;
    return text;
}

bool isLanguageCode(const QString& code) {
    static const QRegularExpression pattern(
        QStringLiteral("^[A-Za-z]{2,3}(-[A-Za-z0-9]{2,8}){0,2}$"));
    return pattern.match(code).hasMatch()
           && QLocale::codeToLanguage(code.section(QLatin1Char('-'), 0, 0))
                  != QLocale::AnyLanguage;
}

QString languageName(const QString& code) {
    const QString name = QLocale::languageToString(
        QLocale::codeToLanguage(code.section(QLatin1Char('-'), 0, 0)));
    return QStringLiteral("%1 (%2)").arg(name, code);
}

template <typename T>
QFuture<T> readyFuture(T value) {
    QPromise<T> promise;
    promise.start();
    QFuture<T> future = promise.future();
    promise.addResult(std::move(value));
    promise.finish();
    return future;
}

}  // namespace

struct AiService::Job {
    QPromise<AiResult> promise;
    QFuture<AiResult> future;
    qint64 articleId = 0;
    QString kind;  // Empty for a request that is not about a stored article.
    QString language;
    qint64 requestId = 0;
    bool finished = false;

    QStringList parts;  // Translation only: what is still to be sent, first one first.
    QStringList done;
    bool truncated = false;
};

struct AiService::SelectorJob {
    QPromise<AiSelectorResult> promise;
    QString html;
    QString condensed;
    QUrl pageUrl;
    int attempt = 0;
};

AiService::AiService(storage::StorageEngine& engine, net::HttpFetcher& fetcher,
                     SettingsStore& settings, platform::IKeychainBridge& keychain, QObject* parent)
    : QObject(parent),
      engine_(engine),
      fetcher_(fetcher),
      settings_(settings),
      keychain_(keychain) {
    connect(&settings_, &SettingsStore::settingChanged, this,
            [this](const QString& key, const QVariant&) {
                if (key == QLatin1String("ai.enabled") && !isEnabled()) cancelAll();
            });
}

AiService::~AiService() {
    cancelAll();
}

net::FetcherOptions AiService::fetcherOptions() {
    net::FetcherOptions options;
    options.inactivityTimeoutMs = kRequestTimeoutMs;
    return options;
}

bool AiService::isEnabled() const {
    return settings_.value(QStringLiteral("ai.enabled")).toBool();
}

QString AiService::defaultLanguage() const {
    const QString chosen =
        settings_.value(QStringLiteral("ai.target_language")).toString().trimmed();
    return chosen.isEmpty() ? QLocale::languageToCode(QLocale::system().language()) : chosen;
}

QUrl AiService::chatEndpoint(const QUrl& base) {
    static const QRegularExpression versioned(QStringLiteral("/v\\d+[a-z0-9]*$"));
    QString path = base.path();
    while (path.endsWith(QLatin1Char('/'))) path.chop(1);
    if (!path.endsWith(QLatin1String("/chat/completions"))) {
        const bool hasVersion =
            versioned.match(path).hasMatch() || path.endsWith(QLatin1String("/openai"));
        path += hasVersion ? QStringLiteral("/chat/completions")
                           : QStringLiteral("/v1/chat/completions");
    }
    QUrl url = base;
    url.setPath(path);
    return url;
}

bool AiService::setApiKey(const QString& key, QString* error) {
    const QString trimmed = key.trimmed();
    return trimmed.isEmpty() ? keychain_.deleteSecret(apiKeyName(), error)
                             : keychain_.setSecret(apiKeyName(), trimmed, error);
}

bool AiService::hasApiKey() const {
    return !keychain_.getSecret(apiKeyName(), nullptr).value_or(QString()).isEmpty();
}

AiService::JobPtr AiService::startJob(qint64 articleId, const QString& kind,
                                      const QString& language) {
    auto job = std::make_shared<Job>();
    job->promise.start();
    job->future = job->promise.future();
    job->articleId = articleId;
    job->kind = kind;
    job->language = language;
    jobs_.append(job);
    if (!isEnabled()) finish(job, failure(AiStatus::Disabled, tr("AI features are turned off.")));
    return job;
}

void AiService::finish(const JobPtr& job, AiResult result) {
    if (job->finished) return;
    job->finished = true;
    jobs_.removeOne(job);
    job->promise.addResult(std::move(result));
    job->promise.finish();
}

void AiService::cancelArticle(qint64 articleId) {
    const QVector<JobPtr> jobs = jobs_;
    for (const JobPtr& job : jobs) {
        if (job->kind.isEmpty() || job->articleId != articleId) continue;
        fetcher_.cancel(job->requestId);
        finish(job, failure(AiStatus::Canceled, tr("Canceled.")));
    }
}

void AiService::cancelAll() {
    const QVector<JobPtr> jobs = jobs_;
    for (const JobPtr& job : jobs) {
        fetcher_.cancel(job->requestId);
        finish(job, failure(AiStatus::Canceled, tr("Canceled.")));
    }
}

QFuture<AiResult> AiService::summarize(qint64 articleId, bool regenerate) {
    return runArticleJob(articleId, QStringLiteral("summary"), QStringLiteral(""), regenerate);
}

QFuture<AiResult> AiService::translate(qint64 articleId, const QString& targetLang,
                                       bool regenerate) {
    const QString code = targetLang.isEmpty() ? defaultLanguage() : targetLang;
    return runArticleJob(articleId, QStringLiteral("translation"), code, regenerate);
}

QFuture<AiResult> AiService::runArticleJob(qint64 articleId, const QString& kind,
                                           const QString& language, bool regenerate) {
    for (const JobPtr& running : std::as_const(jobs_)) {
        if (running->articleId == articleId && running->kind == kind
            && running->language == language) {
            return running->future;
        }
    }
    const JobPtr job = startJob(articleId, kind, language);
    if (job->finished) return job->future;
    if (!language.isEmpty() && !isLanguageCode(language)) {
        finish(job, failure(AiStatus::InvalidRequest, tr("Choose a language to translate into.")));
        return job->future;
    }

    struct Loaded {
        std::optional<ArticleAiResult> cached;
        std::optional<AiArticleSource> source;
    };
    engine_
        .submit(StoragePriority::Interactive,
                [articleId, kind, language, regenerate](StorageContext& context) {
                    ArticleAiRepository repository(context.db);
                    Loaded loaded;
                    bool found = false;
                    ArticleAiResult cached;
                    if (!regenerate) {
                        logStorageError(
                            repository.find(articleId, kind, language, &cached, &found));
                    }
                    if (found) loaded.cached = cached;
                    AiArticleSource source;
                    logStorageError(repository.source(articleId, &source, &found));
                    if (found) loaded.source = source;
                    return loaded;
                })
        .then(this, [this, job](QFuture<Loaded> future) {
            if (job->finished) return;
            const Loaded loaded = resultOf(future).value_or(Loaded{});
            if (!loaded.source || loaded.source->text.trimmed().isEmpty()) {
                finish(job, failure(AiStatus::InvalidRequest, tr("This article has no text.")));
                return;
            }
            const bool isSummary = job->language.isEmpty();
            const qsizetype limit = isSummary ? kAiSummaryMaxChars : kAiTranslationMaxChars;
            job->truncated = loaded.source->text.size() > limit;
            if (loaded.cached) {
                AiResult result;
                result.status = AiStatus::Ok;
                result.content = loaded.cached->content;
                result.model = loaded.cached->model;
                result.fromCache = true;
                result.truncated = job->truncated;
                finish(job, result);
                return;
            }
            if (isSummary) {
                send(job, summaryPrompt(loaded.source->title, loaded.source->text, {}),
                     net::FetchLane::Interactive,
                     [this, job](const AiResult& reply) { store(job, reply); });
                return;
            }
            const QString text = loaded.source->title + QStringLiteral("\n\n")
                                 + clipText(loaded.source->text, kAiTranslationMaxChars);
            job->parts = splitText(text, kAiTranslationChunkChars);
            nextPart(job);
        });
    return job->future;
}

// One request at a time: a local server works through them one by one anyway, and a failure then
// costs no further calls.
void AiService::nextPart(const JobPtr& job) {
    const QString part = job->parts.takeFirst();
    send(job, translationPrompt(part.trimmed(), languageName(job->language)),
         net::FetchLane::Interactive, [this, job](const AiResult& reply) {
             if (!reply.ok()) {
                 finish(job, reply);
                 return;
             }
             job->done.append(reply.content);
             if (!job->parts.isEmpty()) {
                 nextPart(job);
                 return;
             }
             AiResult whole = reply;
             whole.content = job->done.join(QStringLiteral("\n\n"));
             store(job, whole);
         });
}

void AiService::store(const JobPtr& job, AiResult result) {
    if (!result.ok()) {
        finish(job, std::move(result));
        return;
    }
    result.truncated = job->truncated;
    ArticleAiResult row;
    row.articleId = job->articleId;
    row.kind = job->kind;
    row.targetLang = job->language;
    row.model = result.model;
    row.content = result.content;
    row.createdAt = QDateTime::currentSecsSinceEpoch();
    engine_
        .submit(StoragePriority::Interactive,
                [row](StorageContext& context) {
                    // Fails when the article was deleted meanwhile; the user still gets the text.
                    logStorageError(ArticleAiRepository(context.db).upsert(row));
                    return true;
                })
        .then(this, [this, job, result](QFuture<bool> future) {
            resultOf(future);
            finish(job, result);
        });
}

void AiService::send(const JobPtr& job, const AiPrompt& prompt, net::FetchLane lane,
                     std::function<void(const AiResult&)> onReply) {
    if (!isEnabled()) {
        finish(job, failure(AiStatus::Disabled, tr("AI features are turned off.")));
        return;
    }
    const EndpointCheck base =
        checkEndpoint(settings_.value(QStringLiteral("ai.base_url")).toString());
    if (!base.error.isEmpty()) {
        finish(job, failure(AiStatus::NotConfigured, base.error));
        return;
    }
    const QString model = settings_.value(QStringLiteral("ai.model")).toString().trimmed();
    if (model.isEmpty()) {
        finish(job, failure(AiStatus::NotConfigured, tr("Enter the name of a model.")));
        return;
    }
    // Read for every request, so the key is never kept in memory longer than that.
    QString keyError;
    const QString apiKey = keychain_.getSecret(apiKeyName(), &keyError).value_or(QString());
    if (!keyError.isEmpty()) {
        finish(job, failure(AiStatus::NotConfigured,
                            tr("The API key could not be read from the Keychain.")));
        return;
    }

    const auto message = [](const char* role, const QString& content) {
        return QJsonObject{{QStringLiteral("role"), QLatin1String(role)},
                           {QStringLiteral("content"), content}};
    };
    const QJsonObject body{
        {QStringLiteral("model"), model},
        {QStringLiteral("stream"), false},
        {QStringLiteral("messages"),
         QJsonArray{message("system", prompt.system), message("user", prompt.user)}}};

    net::FetchRequest request;
    request.requestId = fetcher_.nextRequestId();
    request.lane = lane;
    request.kind = FetchKind::Ai;
    request.url = chatEndpoint(base.url);
    request.method = "POST";
    request.acceptHeader = QStringLiteral("application/json");
    request.postBody = QJsonDocument(body).toJson(QJsonDocument::Compact);
    request.extraHeaders.emplaceBack(QByteArrayLiteral("Content-Type"),
                                     QByteArrayLiteral("application/json"));
    if (!apiKey.isEmpty()) {
        request.extraHeaders.emplaceBack(QByteArrayLiteral("Authorization"),
                                         QByteArrayLiteral("Bearer ") + apiKey.toUtf8());
    }
    request.maxBytes = kReplyMaxBytes;
    request.hardTimeoutMs = kRequestTimeoutMs;
    // A redirect would hand the article to a server the user did not choose.
    request.maxRedirects = 0;
    request.allowLocalhost = isLocalEndpoint(base.url);
    job->requestId = request.requestId;

    fetcher_.fetch(std::move(request))
        .then(this, [this, job, model, apiKey, onReply = std::move(onReply)](
                        const net::FetchResult& response) {
            if (job->finished) return;
            const auto fail = [&](AiStatus status, const QString& text) {
                core::Logger::get("ai")->warn("request failed: {} http={}",
                                              net::fetchStatusName(response.status),
                                              response.httpStatus);
                onReply(failure(status, text));
            };
            const QString detail = providerMessage(*response.body, apiKey);
            const auto withDetail = [&detail](const QString& text) {
                return detail.isEmpty() ? text : text + QLatin1Char(' ') + detail;
            };
            switch (response.status) {
                case net::FetchStatus::Ok:
                    break;
                case net::FetchStatus::HttpError:
                    if (response.httpStatus == 401 || response.httpStatus == 403) {
                        fail(AiStatus::Unauthorized,
                             withDetail(tr("The server refused the API key.")));
                    } else if (response.httpStatus == 429) {
                        fail(AiStatus::RateLimited,
                             withDetail(tr("The server's request limit is reached. Try later.")));
                    } else {
                        fail(AiStatus::BadResponse, withDetail(tr("The server answered with error %1.")
                                                                   .arg(response.httpStatus)));
                    }
                    return;
                case net::FetchStatus::TooManyRedirects:
                    fail(AiStatus::BadResponse,
                         tr("The server redirects to another address. Enter that address instead."));
                    return;
                case net::FetchStatus::Timeout:
                    fail(AiStatus::NetworkError, tr("The server did not answer in time."));
                    return;
                case net::FetchStatus::TooLarge:
                case net::FetchStatus::NotModified:
                    fail(AiStatus::BadResponse, tr("The server's answer could not be read."));
                    return;
                case net::FetchStatus::Canceled:
                    finish(job, failure(AiStatus::Canceled, tr("Canceled.")));
                    return;
                case net::FetchStatus::NetworkError:
                case net::FetchStatus::BlockedUrl:
                    fail(AiStatus::NetworkError, tr("The AI server could not be reached."));
                    return;
            }
            bool cutOff = false;
            const std::optional<QString> text = replyText(*response.body, &cutOff);
            if (!text) {
                fail(AiStatus::BadResponse,
                     withDetail(tr("The server's answer contained no text.")));
                return;
            }
            AiResult result;
            result.status = AiStatus::Ok;
            // The ellipsis survives in the stored result, where a flag would not.
            result.content = cutOff ? *text + QStringLiteral(" \u2026") : *text;
            result.model = model;
            onReply(result);
        });
}

QFuture<AiResult> AiService::complete(const AiPrompt& prompt, net::FetchLane lane) {
    const JobPtr job = startJob(0, {}, {});
    if (!job->finished) {
        send(job, prompt, lane, [this, job](const AiResult& reply) { finish(job, reply); });
    }
    return job->future;
}

QFuture<AiResult> AiService::testConnection() {
    return complete({QStringLiteral("Answer with one word."), QStringLiteral("Say: ready")},
                    net::FetchLane::Interactive);
}

QFuture<AiSelectorResult> AiService::suggestSelectors(const QString& pageHtml,
                                                      const QUrl& pageUrl) {
    AiSelectorResult refused;
    if (!isEnabled()) {
        refused.status = AiStatus::Disabled;
        refused.message = tr("AI features are turned off.");
        return readyFuture(refused);
    }
    if (!selectorRunner_ || pageHtml.trimmed().isEmpty()) {
        refused.status = AiStatus::InvalidRequest;
        refused.message = tr("There is no page to look at.");
        return readyFuture(refused);
    }
    auto job = std::make_shared<SelectorJob>();
    job->promise.start();
    job->html = pageHtml;
    job->pageUrl = pageUrl;
    QFuture<AiSelectorResult> future = job->promise.future();
    QtConcurrent::run([pageHtml] { return condenseHtml(pageHtml, kAiSelectorPageChars); })
        .then(this, [this, job](const QString& condensed) {
            job->condensed = condensed;
            trySelectors(job, {});
        });
    return future;
}

void AiService::trySelectors(const std::shared_ptr<SelectorJob>& job,
                             const QString& previousProblem) {
    ++job->attempt;
    const auto end = [job](AiSelectorResult result) {
        job->promise.addResult(std::move(result));
        job->promise.finish();
    };
    const auto retryOrEnd = [this, job, end](const QString& problem) {
        if (job->attempt < kSelectorAttempts) {
            trySelectors(job, problem);
            return;
        }
        AiSelectorResult result;
        result.status = AiStatus::BadResponse;
        result.message = tr("No working selectors were found for this page.");
        end(result);
    };
    complete(selectorPrompt(job->condensed, previousProblem), net::FetchLane::Interactive)
        .then(this, [this, job, end, retryOrEnd](const AiResult& reply) {
            if (!reply.ok()) {
                AiSelectorResult result;
                result.status = reply.status;
                result.message = reply.message;
                end(result);
                return;
            }
            const std::optional<SelectorSuggestion> selectors = parseSelectorReply(reply.content);
            if (!selectors) {
                retryOrEnd(QStringLiteral("it was not the requested JSON"));
                return;
            }
            QtConcurrent::run([runner = selectorRunner_, job, selectors = *selectors] {
                return runner(job->html, job->pageUrl, selectors);
            }).then(this, [end, retryOrEnd, selectors](QFuture<SelectorProbe> future) {
                const SelectorProbe probe = resultOf(future).value_or(SelectorProbe{});
                if (probe.itemCount < kMinSelectorItems) {
                    retryOrEnd(probe.error.isEmpty()
                                   ? QStringLiteral("it selected %1 usable items")
                                         .arg(probe.itemCount)
                                   : clipText(probe.error, 200));
                    return;
                }
                AiSelectorResult result;
                result.status = AiStatus::Ok;
                result.selectors = *selectors;
                result.itemCount = probe.itemCount;
                end(result);
            });
        });
}

}  // namespace tide::services
