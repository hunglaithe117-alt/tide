// Reliable delivery worker for Slack, Discord, Teams, Webhooks, Telegram and SMTP email.
//
// URLs, bot tokens, HMAC secrets and SMTP passwords live exclusively in macOS Keychain — never in
// SQLite or logs. Retries 3 times with backoff, respects 429 Retry-After, then dead-letters.
#pragma once

#include <QFuture>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>

#include "net/smtp_session.h"
#include "services/ingest_pipeline.h"
#include "services/outbox_payload.h"
#include "storage/repositories/outbox_repository.h"

namespace tide::net {
class HttpFetcher;
}
namespace tide::platform {
class IKeychainBridge;
}
namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

class SettingsStore;

struct OutboxTarget {
    QString id;    // Stable target_key stored in outbox.target_key.
    QString name;  // User-facing label.
    OutboxKind kind = OutboxKind::Webhook;
    // Non-secret metadata (Telegram chat ID; SMTP host/port/security/from/to).
    QString telegramChatId;
    QString smtpHost;
    quint16 smtpPort = 465;
    net::SmtpSecurity smtpSecurity = net::SmtpSecurity::ImplicitTls;
    QString smtpFrom;
    QString smtpTo;
    bool allowLocalhost = false;
    bool enabled = true;
};

struct OutboxTargetSecrets {
    QString url;           // Slack / Discord / Teams / Webhook destination URL.
    QString signingKey;    // Optional HMAC-SHA256 key for generic Webhook.
    QString telegramToken; // Telegram Bot API token.
    QString smtpUsername;
    QString smtpPassword;
    bool removeSigningKey = false;  // Stop signing; an empty signingKey keeps the saved one.
};

struct OutboxWorkerOptions {
    std::function<qint64()> now;
    QVector<qint64> backoffSeconds{30, 300, 1800};
    QUrl telegramApiOrigin{QStringLiteral("https://api.telegram.org")};
    net::SmtpSessionOptions smtpOptions;
    bool allowLocalhostForTests = false;
};

class OutboxWorker : public QObject {
    Q_OBJECT

public:
    OutboxWorker(storage::StorageEngine& engine, net::HttpFetcher& fetcher, SettingsStore& settings,
                 platform::IKeychainBridge* keychain, OutboxWorkerOptions options = {},
                 QObject* parent = nullptr);
    ~OutboxWorker() override;

    void start();
    void stop();

    // Target CRUD: metadata in `integrations.targets`, secrets in Keychain.
    QVector<OutboxTarget> targets() const;
    std::optional<OutboxTarget> target(const QString& targetId) const;
    // The id for a new target of this name, unlike that of any existing one.
    QString newTargetId(const QString& name) const;
    // Where a target sends, safe to show: the host alone. Empty when nothing is saved.
    QString redactedHost(const QString& targetId) const;
    bool hasSigningKey(const QString& targetId) const;
    bool saveTarget(const OutboxTarget& target, const OutboxTargetSecrets& secrets, QString* error);
    QFuture<bool> removeTarget(const QString& targetId);

    // Enqueue one article or test payload for immediate delivery.
    QFuture<bool> enqueueArticle(const QString& targetId, qint64 articleId);
    QFuture<bool> enqueueTest(const QString& targetId);
    // For IngestPipeline::WebhookEnqueuer (runs on storage thread inside ingest transaction).
    IngestPipeline::WebhookEnqueuer ingestEnqueuer() const;

    // Dead-letter management.
    QFuture<QVector<storage::OutboxRow>> deadLetters();
    QFuture<bool> retryDead(qint64 id = 0);
    QFuture<bool> discardDead(qint64 id = 0);

    // Process due rows now (also called by timer).
    void drainNow();

    static QString urlSecretKey(const QString& targetId);
    static QString signingSecretKey(const QString& targetId);
    static QString telegramTokenKey(const QString& targetId);
    static QString smtpUserKey(const QString& targetId);
    static QString smtpPasswordKey(const QString& targetId);

signals:
    void delivered(qint64 outboxId, const QString& targetId);
    void failedAttempt(qint64 outboxId, const QString& targetId, bool dead, const QString& error);
    void targetsChanged();

private:
    void scheduleNext();
    void processBatch(const QVector<storage::OutboxRow>& rows);
    void deliverRow(const storage::OutboxRow& row);
    void deliverHttp(const storage::OutboxRow& row, const OutboxTarget& target,
                     const QJsonObject& payload);
    void deliverEmail(const storage::OutboxRow& row, const OutboxTarget& target,
                      const QJsonObject& payload);
    void finishSuccess(qint64 outboxId, const QString& targetId);
    void finishFailure(const storage::OutboxRow& row, const QString& error,
                       std::optional<qint64> retryAfterSecs = std::nullopt,
                       bool permanent = false);
    QVector<OutboxTarget> parseTargetsJson(const QString& json) const;

    storage::StorageEngine& engine_;
    net::HttpFetcher& fetcher_;
    SettingsStore& settings_;
    platform::IKeychainBridge* const keychain_;
    OutboxWorkerOptions options_;

    QTimer timer_;
    bool running_ = false;
    bool draining_ = false;
    int inFlight_ = 0;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace tide::services
