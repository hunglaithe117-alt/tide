// Summaries, translations and other language-model requests, sent to the server the user chose.
//
// Any server with an OpenAI-style chat endpoint works, local or remote. This is the only feature
// that sends article text off the machine, so nothing here runs unless `ai.enabled` is true: every
// entry point and the one place that sends a request check it, and switching it off cancels what is
// running.
#pragma once

#include <QFuture>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QVector>

#include <functional>
#include <memory>

#include "net/http_fetcher.h"
#include "services/ai_prompts.h"

namespace tide::platform {
class IKeychainBridge;
}
namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

class SettingsStore;

enum class AiStatus {
    Ok,
    Disabled,
    NotConfigured,   // Address or model is missing or not acceptable, or the Keychain failed.
    InvalidRequest,  // Nothing to work on, or an unknown language.
    Unauthorized,
    RateLimited,
    NetworkError,
    BadResponse,
    Canceled
};

struct AiResult {
    AiStatus status = AiStatus::Canceled;
    QString content;  // Untrusted text. Show it through aiTextToHtml() only.
    QString model;
    bool fromCache = false;
    // The article was longer than the limits in ai_prompts.h, so the result covers its beginning.
    bool truncated = false;
    QString message;  // One line for the user when status is not Ok.

    bool ok() const { return status == AiStatus::Ok; }
};

struct SelectorProbe {
    int itemCount = 0;  // Items that have both a title and a link.
    QString error;      // For example an invalid selector.
};

struct AiSelectorResult {
    AiStatus status = AiStatus::Canceled;
    SelectorSuggestion selectors;
    int itemCount = 0;
    QString message;
};

class AiService : public QObject {
    Q_OBJECT

public:
    // Runs selectors against a page the way the HTML page adapter does. Called on a pool thread.
    using SelectorRunner = std::function<SelectorProbe(const QString& pageHtml, const QUrl& pageUrl,
                                                       const SelectorSuggestion& selectors)>;

    // `fetcher` should be a separate instance made with fetcherOptions(). All references must
    // outlive the service.
    AiService(storage::StorageEngine& engine, net::HttpFetcher& fetcher, SettingsStore& settings,
              platform::IKeychainBridge& keychain, QObject* parent = nullptr);
    ~AiService() override;

    // A model may think for minutes before its first byte, which the normal fetcher takes for a
    // dead connection.
    static net::FetcherOptions fetcherOptions();

    bool isEnabled() const;

    // Answers from the stored result unless `regenerate` is set. Asking again for something that is
    // already running returns the same future.
    QFuture<AiResult> summarize(qint64 articleId, bool regenerate = false);
    // `targetLang` is a language code such as "vi" or "pt-BR". Empty means the user's setting.
    QFuture<AiResult> translate(qint64 articleId, const QString& targetLang = {},
                                bool regenerate = false);
    // Sends one tiny request without article text.
    QFuture<AiResult> testConnection();
    // One request, one reply, nothing stored.
    QFuture<AiResult> complete(const AiPrompt& prompt, net::FetchLane lane);

    // Without a runner, suggestSelectors() refuses: it never returns untested selectors.
    void setSelectorRunner(SelectorRunner runner) { selectorRunner_ = std::move(runner); }
    QFuture<AiSelectorResult> suggestSelectors(const QString& pageHtml, const QUrl& pageUrl);

    void cancelArticle(qint64 articleId);
    void cancelAll();

    // The key lives in the Keychain only. An empty key removes it. `error` may be null.
    bool setApiKey(const QString& key, QString* error);
    bool hasApiKey() const;

    // The chat endpoint for a base address: with or without "/v1", or the full endpoint.
    static QUrl chatEndpoint(const QUrl& base);
    // The user's setting, or the system language.
    QString defaultLanguage() const;

private:
    struct Job;
    struct SelectorJob;
    using JobPtr = std::shared_ptr<Job>;

    JobPtr startJob(qint64 articleId, const QString& kind, const QString& language);
    QFuture<AiResult> runArticleJob(qint64 articleId, const QString& kind, const QString& language,
                                    bool regenerate);
    void loadSource(const JobPtr& job);
    void nextPart(const JobPtr& job);
    void send(const JobPtr& job, const AiPrompt& prompt, net::FetchLane lane,
              std::function<void(const AiResult&)> onReply);
    void store(const JobPtr& job, AiResult result);
    void finish(const JobPtr& job, AiResult result);
    void trySelectors(const std::shared_ptr<SelectorJob>& job, const QString& previousProblem);

    storage::StorageEngine& engine_;
    net::HttpFetcher& fetcher_;
    SettingsStore& settings_;
    platform::IKeychainBridge& keychain_;
    SelectorRunner selectorRunner_;
    QVector<JobPtr> jobs_;
};

}  // namespace tide::services
