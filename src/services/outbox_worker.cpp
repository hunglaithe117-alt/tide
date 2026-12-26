#include "services/outbox_worker.h"

#include <QDateTime>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QPromise>
#include <QThread>
#include <QUrl>

#include <algorithm>

#include "core/log.h"
#include "core/log_redact.h"
#include "net/http_fetcher.h"
#include "net/smtp_message.h"
#include "platform/interfaces/keychain_bridge.h"
#include "services/settings_store.h"
#include "storage/repositories/article_export_repository.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

QString securityName(net::SmtpSecurity s) {
    switch (s) {
        case net::SmtpSecurity::ImplicitTls: return QStringLiteral("implicit");
        case net::SmtpSecurity::StartTls: return QStringLiteral("starttls");
        case net::SmtpSecurity::None: return QStringLiteral("none");
    }
    return QStringLiteral("implicit");
}

net::SmtpSecurity securityFromName(const QString& name) {
    if (name == QLatin1String("starttls")) return net::SmtpSecurity::StartTls;
    if (name == QLatin1String("none")) return net::SmtpSecurity::None;
    return net::SmtpSecurity::ImplicitTls;
}

bool isLoopbackHost(const QString& host) {
    const QString lower = host.trimmed().toLower();
    if (lower == QLatin1String("localhost")) return true;
    QHostAddress addr;
    return addr.setAddress(lower) && addr.isLoopback();
}

QString sanitizeOutboxError(const QString& raw, const QUrl& destination) {
    if (raw.isEmpty()) return raw;
    QString out = raw;
    if (destination.isValid()) {
        const QString full = destination.toString();
        if (!full.isEmpty()) {
            out.replace(full, core::redactUrlForLog(destination));
        }
        const QString path = destination.path();
        if (path.size() > 6 && path != QLatin1String("/")) {
            out.replace(path, QStringLiteral("/***"));
        }
    }
    return out;
}

constexpr qint64 kMinRetryAfterSecs = 60;
constexpr qint64 kMaxRetryAfterSecs = 24 * 60 * 60;

}  // namespace

QString OutboxWorker::urlSecretKey(const QString& targetId) {
    return QStringLiteral("webhook.%1.url").arg(targetId);
}
QString OutboxWorker::signingSecretKey(const QString& targetId) {
    return QStringLiteral("webhook.%1.secret").arg(targetId);
}
QString OutboxWorker::telegramTokenKey(const QString& targetId) {
    return QStringLiteral("telegram.%1.token").arg(targetId);
}
QString OutboxWorker::smtpUserKey(const QString& targetId) {
    return QStringLiteral("email.%1.username").arg(targetId);
}
QString OutboxWorker::smtpPasswordKey(const QString& targetId) {
    return QStringLiteral("email.%1.password").arg(targetId);
}

OutboxWorker::OutboxWorker(storage::StorageEngine& engine, net::HttpFetcher& fetcher,
                           SettingsStore& settings, platform::IKeychainBridge* keychain,
                           OutboxWorkerOptions options, QObject* parent)
    : QObject(parent),
      engine_(engine),
      fetcher_(fetcher),
      settings_(settings),
      keychain_(keychain),
      options_(std::move(options)) {
    if (!options_.now) {
        options_.now = [] { return QDateTime::currentSecsSinceEpoch(); };
    }
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &OutboxWorker::drainNow);
}

OutboxWorker::~OutboxWorker() {
    *alive_ = false;
    stop();
}

void OutboxWorker::start() {
    if (running_) return;
    running_ = true;
    drainNow();
}

void OutboxWorker::stop() {
    running_ = false;
    timer_.stop();
}

QVector<OutboxTarget> OutboxWorker::parseTargetsJson(const QString& json) const {
    QVector<OutboxTarget> out;
    const QJsonDocument doc = QJsonDocument::fromJson(json.toUtf8());
    if (!doc.isArray()) return out;
    for (const QJsonValue& v : doc.array()) {
        const QJsonObject obj = v.toObject();
        const auto kind = outboxKindFromName(obj.value(QLatin1String("kind")).toString());
        const QString id = obj.value(QLatin1String("id")).toString().trimmed();
        if (!kind || id.isEmpty()) continue;
        OutboxTarget t;
        t.id = id;
        t.name = obj.value(QLatin1String("name")).toString(id);
        t.kind = *kind;
        t.telegramChatId = obj.value(QLatin1String("telegramChatId")).toString();
        t.smtpHost = obj.value(QLatin1String("smtpHost")).toString();
        t.smtpPort = static_cast<quint16>(obj.value(QLatin1String("smtpPort")).toInt(465));
        t.smtpSecurity = securityFromName(obj.value(QLatin1String("smtpSecurity")).toString());
        t.smtpFrom = obj.value(QLatin1String("smtpFrom")).toString();
        t.smtpTo = obj.value(QLatin1String("smtpTo")).toString();
        t.allowLocalhost = obj.value(QLatin1String("allowLocalhost")).toBool(false);
        t.enabled = obj.value(QLatin1String("enabled")).toBool(true);
        out.append(std::move(t));
    }
    return out;
}

QVector<OutboxTarget> OutboxWorker::targets() const {
    return parseTargetsJson(settings_.value(QStringLiteral("integrations.targets")).toString());
}

std::optional<OutboxTarget> OutboxWorker::target(const QString& targetId) const {
    for (const OutboxTarget& t : targets()) {
        if (t.id == targetId) return t;
    }
    return std::nullopt;
}

QString OutboxWorker::newTargetId(const QString& name) const {
    const QString base = name.trimmed().toLower().replace(QLatin1Char(' '), QLatin1Char('-'));
    if (base.isEmpty()) return {};
    QString id = base;
    for (int n = 2; target(id).has_value(); ++n) id = base + QLatin1Char('-') + QString::number(n);
    return id;
}

QString OutboxWorker::redactedHost(const QString& targetId) const {
    const auto found = target(targetId);
    if (!found) return {};
    if (found->kind == OutboxKind::Telegram) return options_.telegramApiOrigin.host();
    if (found->kind == OutboxKind::Email) return found->smtpHost;
    if (keychain_ == nullptr) return {};
    QString ignored;
    // Host only: user info, path and query are all places a webhook keeps its secret.
    return QUrl(keychain_->getSecret(urlSecretKey(targetId), &ignored).value_or(QString())).host();
}

bool OutboxWorker::hasSigningKey(const QString& targetId) const {
    if (keychain_ == nullptr) return false;
    QString ignored;
    const auto key = keychain_->getSecret(signingSecretKey(targetId), &ignored);
    return key && !key->isEmpty();
}

bool OutboxWorker::saveTarget(const OutboxTarget& t, const OutboxTargetSecrets& secrets,
                              QString* error) {
    if (t.id.trimmed().isEmpty()) {
        if (error) *error = tr("Target id is required.");
        return false;
    }
    if (keychain_ == nullptr) {
        if (error) *error = tr("Keychain is unavailable.");
        return false;
    }

    const bool isExisting = target(t.id).has_value();
    const bool localAllowed =
        options_.allowLocalhostForTests
        || (t.allowLocalhost
            && settings_.value(QStringLiteral("network.allow_local_feeds")).toBool());

    if (t.kind == OutboxKind::Telegram) {
        if (t.telegramChatId.trimmed().isEmpty()) {
            if (error) *error = tr("Telegram chat ID is required.");
            return false;
        }
        if (!isExisting && secrets.telegramToken.trimmed().isEmpty()) {
            if (error) *error = tr("Telegram bot token is required.");
            return false;
        }
    } else if (t.kind == OutboxKind::Email) {
        if (t.smtpHost.trimmed().isEmpty() || t.smtpFrom.trimmed().isEmpty()
            || t.smtpTo.trimmed().isEmpty()) {
            if (error) *error = tr("SMTP host, sender, and recipient are required.");
            return false;
        }
    } else {
        if (!isExisting && secrets.url.trimmed().isEmpty()) {
            if (error) *error = tr("Webhook URL is required.");
            return false;
        }
        if (!secrets.url.isEmpty()) {
            const QUrl parsed(secrets.url.trimmed());
            const QString scheme = parsed.scheme().toLower();
            if (!parsed.isValid() || parsed.host().isEmpty()) {
                if (error) *error = tr("Webhook URL must be a valid URL.");
                return false;
            }
            if (scheme == QLatin1String("http")) {
                if (!isLoopbackHost(parsed.host()) || !localAllowed) {
                    if (error) {
                        *error = tr("Webhook URL must use https:// (http:// is only allowed for "
                                    "localhost when local feeds are enabled).");
                    }
                    return false;
                }
            } else if (scheme != QLatin1String("https")) {
                if (error) *error = tr("Webhook URL must use https://.");
                return false;
            }
        }
    }

    if (!secrets.url.isEmpty() && !keychain_->setSecret(urlSecretKey(t.id), secrets.url, error)) {
        return false;
    }
    if (secrets.removeSigningKey && secrets.signingKey.isEmpty()
        && !keychain_->deleteSecret(signingSecretKey(t.id), error)) {
        return false;
    }
    if (!secrets.signingKey.isEmpty()
        && !keychain_->setSecret(signingSecretKey(t.id), secrets.signingKey, error)) {
        return false;
    }
    if (!secrets.telegramToken.isEmpty()
        && !keychain_->setSecret(telegramTokenKey(t.id), secrets.telegramToken, error)) {
        return false;
    }
    if (!secrets.smtpUsername.isEmpty()
        && !keychain_->setSecret(smtpUserKey(t.id), secrets.smtpUsername, error)) {
        return false;
    }
    if (!secrets.smtpPassword.isEmpty()
        && !keychain_->setSecret(smtpPasswordKey(t.id), secrets.smtpPassword, error)) {
        return false;
    }

    QVector<OutboxTarget> list = targets();
    bool replaced = false;
    for (OutboxTarget& existing : list) {
        if (existing.id == t.id) {
            existing = t;
            replaced = true;
            break;
        }
    }
    if (!replaced) list.append(t);

    QJsonArray arr;
    for (const OutboxTarget& item : list) {
        arr.append(QJsonObject{
            {QStringLiteral("id"), item.id},
            {QStringLiteral("name"), item.name},
            {QStringLiteral("kind"), outboxKindName(item.kind)},
            {QStringLiteral("telegramChatId"), item.telegramChatId},
            {QStringLiteral("smtpHost"), item.smtpHost},
            {QStringLiteral("smtpPort"), static_cast<int>(item.smtpPort)},
            {QStringLiteral("smtpSecurity"), securityName(item.smtpSecurity)},
            {QStringLiteral("smtpFrom"), item.smtpFrom},
            {QStringLiteral("smtpTo"), item.smtpTo},
            {QStringLiteral("allowLocalhost"), item.allowLocalhost},
            {QStringLiteral("enabled"), item.enabled},
        });
    }
    const QString json = QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
    settings_.set(QStringLiteral("integrations.targets"), json);
    emit targetsChanged();
    return true;
}

QFuture<bool> OutboxWorker::removeTarget(const QString& targetId) {
    if (keychain_ != nullptr) {
        QString ignored;
        keychain_->deleteSecret(urlSecretKey(targetId), &ignored);
        keychain_->deleteSecret(signingSecretKey(targetId), &ignored);
        keychain_->deleteSecret(telegramTokenKey(targetId), &ignored);
        keychain_->deleteSecret(smtpUserKey(targetId), &ignored);
        keychain_->deleteSecret(smtpPasswordKey(targetId), &ignored);
    }

    QVector<OutboxTarget> list = targets();
    QJsonArray arr;
    for (const OutboxTarget& item : list) {
        if (item.id == targetId) continue;
        arr.append(QJsonObject{
            {QStringLiteral("id"), item.id},
            {QStringLiteral("name"), item.name},
            {QStringLiteral("kind"), outboxKindName(item.kind)},
            {QStringLiteral("telegramChatId"), item.telegramChatId},
            {QStringLiteral("smtpHost"), item.smtpHost},
            {QStringLiteral("smtpPort"), static_cast<int>(item.smtpPort)},
            {QStringLiteral("smtpSecurity"), securityName(item.smtpSecurity)},
            {QStringLiteral("smtpFrom"), item.smtpFrom},
            {QStringLiteral("smtpTo"), item.smtpTo},
            {QStringLiteral("allowLocalhost"), item.allowLocalhost},
            {QStringLiteral("enabled"), item.enabled},
        });
    }
    settings_.set(QStringLiteral("integrations.targets"),
                  QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)));
    emit targetsChanged();

    return engine_.submit(storage::StoragePriority::Background,
                          [targetId](storage::StorageContext& ctx) {
                              storage::OutboxRepository repo(ctx.db);
                              return !repo.removeForTarget(targetId).has_value();
                          });
}

QFuture<bool> OutboxWorker::enqueueArticle(const QString& targetId, qint64 articleId) {
    const auto tgt = target(targetId);
    if (!tgt) {
        QPromise<bool> p;
        p.start();
        p.addResult(false);
        p.finish();
        return p.future();
    }
    const QString kindName = outboxKindName(tgt->kind);
    const qint64 now = options_.now();
    auto future = engine_.submit(
        storage::StoragePriority::Background,
        [targetId, kindName, articleId, now](storage::StorageContext& ctx) {
            storage::ArticleExportRepository articles(ctx.db);
            QVector<storage::ExportArticle> loaded;
            if (articles.load({articleId}, kPayloadTextLength, &loaded) || loaded.isEmpty()) {
                return false;
            }
            storage::OutboxRow row;
            row.kind = kindName;
            row.targetKey = targetId;
            row.payloadJson = QString::fromUtf8(
                QJsonDocument(articlePayload(loaded.first())).toJson(QJsonDocument::Compact));
            row.createdAt = now;
            row.nextAttemptAt = now;
            row.maxAttempts = 4;
            storage::OutboxRepository repo(ctx.db);
            qint64 id = 0;
            return !repo.insert(row, &id).has_value();
        });
    future.then(this, [this, alive = alive_](bool ok) {
        if (*alive && ok && running_) drainNow();
    });
    return future;
}

QFuture<bool> OutboxWorker::enqueueTest(const QString& targetId) {
    const auto tgt = target(targetId);
    if (!tgt) {
        QPromise<bool> p;
        p.start();
        p.addResult(false);
        p.finish();
        return p.future();
    }
    const QString kindName = outboxKindName(tgt->kind);
    const qint64 now = options_.now();
    auto future = engine_.submit(
        storage::StoragePriority::Background, [targetId, kindName, now](storage::StorageContext& ctx) {
            storage::OutboxRow row;
            row.kind = kindName;
            row.targetKey = targetId;
            row.payloadJson =
                QString::fromUtf8(QJsonDocument(testPayload()).toJson(QJsonDocument::Compact));
            row.createdAt = now;
            row.nextAttemptAt = now;
            row.maxAttempts = 4;
            storage::OutboxRepository repo(ctx.db);
            qint64 id = 0;
            return !repo.insert(row, &id).has_value();
        });
    future.then(this, [this, alive = alive_](bool ok) {
        if (*alive && ok && running_) drainNow();
    });
    return future;
}

IngestPipeline::WebhookEnqueuer OutboxWorker::ingestEnqueuer() const {
    auto* self = const_cast<OutboxWorker*>(this);
    return [this, self](storage::Database& db, const QString& targetKey, qint64 articleId,
                  qint64 now) -> std::optional<storage::StorageError> {
        QString kindName = QStringLiteral("webhook");
        // Snapshot the kind from settings without touching the UI thread: SettingsStore::value is
        // mutex-guarded.
        const QString json = settings_.value(QStringLiteral("integrations.targets")).toString();
        for (const OutboxTarget& t : parseTargetsJson(json)) {
            if (t.id == targetKey) {
                kindName = outboxKindName(t.kind);
                break;
            }
        }
        storage::ArticleExportRepository articles(db);
        QVector<storage::ExportArticle> loaded;
        if (auto err = articles.load({articleId}, kPayloadTextLength, &loaded)) return err;
        if (loaded.isEmpty()) return std::nullopt;

        storage::OutboxRow row;
        row.kind = kindName;
        row.targetKey = targetKey;
        row.payloadJson = QString::fromUtf8(
            QJsonDocument(articlePayload(loaded.first())).toJson(QJsonDocument::Compact));
        row.createdAt = now;
        row.nextAttemptAt = now;
        row.maxAttempts = 4;
        storage::OutboxRepository repo(db);
        qint64 id = 0;
        if (auto failure = repo.insert(row, &id)) return failure;
        // Wake the worker. Its query goes to the same storage thread, so it runs after the command
        // that holds this transaction has committed.
        QMetaObject::invokeMethod(
            self,
            [self] {
                if (self->running_) self->drainNow();
            },
            Qt::QueuedConnection);
        return std::nullopt;
    };
}

QFuture<QVector<storage::OutboxRow>> OutboxWorker::deadLetters() {
    return engine_.submit(storage::StoragePriority::Background,
                          [](storage::StorageContext& ctx) {
                              QVector<storage::OutboxRow> rows;
                              storage::OutboxRepository repo(ctx.db);
                              repo.deadLetters(&rows);
                              return rows;
                          });
}

QFuture<bool> OutboxWorker::retryDead(qint64 id) {
    const qint64 now = options_.now();
    auto future = engine_.submit(storage::StoragePriority::Background,
                                 [id, now](storage::StorageContext& ctx) {
                                     storage::OutboxRepository repo(ctx.db);
                                     return !repo.retryDead(id, now).has_value();
                                 });
    future.then(this, [this, alive = alive_](bool ok) {
        if (*alive && ok && running_) drainNow();
    });
    return future;
}

QFuture<bool> OutboxWorker::discardDead(qint64 id) {
    return engine_.submit(storage::StoragePriority::Background,
                          [id](storage::StorageContext& ctx) {
                              storage::OutboxRepository repo(ctx.db);
                              return !repo.discardDead(id).has_value();
                          });
}

void OutboxWorker::drainNow() {
    if (draining_ || inFlight_ > 0) return;
    draining_ = true;
    const qint64 now = options_.now();
    engine_
        .submit(storage::StoragePriority::Background,
                [now](storage::StorageContext& ctx) {
                    QVector<storage::OutboxRow> rows;
                    storage::OutboxRepository repo(ctx.db);
                    repo.due(now, 10, &rows);
                    return rows;
                })
        .then(this, [this, alive = alive_](const QVector<storage::OutboxRow>& rows) {
            if (!*alive) return;
            draining_ = false;
            if (rows.isEmpty()) {
                scheduleNext();
                return;
            }
            processBatch(rows);
        });
}

void OutboxWorker::scheduleNext() {
    if (!running_) return;
    engine_
        .submit(storage::StoragePriority::Background,
                [](storage::StorageContext& ctx) {
                    std::optional<qint64> next;
                    storage::OutboxRepository repo(ctx.db);
                    repo.nextDueAt(&next);
                    return next;
                })
        .then(this, [this, alive = alive_](const std::optional<qint64>& next) {
            if (!*alive || !running_ || !next) return;
            const qint64 delaySecs = std::max<qint64>(1, *next - options_.now());
            const int delayMs = static_cast<int>(std::min<qint64>(delaySecs * 1000, 300'000));
            timer_.start(delayMs);
        });
}

void OutboxWorker::processBatch(const QVector<storage::OutboxRow>& rows) {
    for (const storage::OutboxRow& row : rows) {
        deliverRow(row);
    }
}

void OutboxWorker::deliverRow(const storage::OutboxRow& row) {
    ++inFlight_;
    const auto tgt = target(row.targetKey);
    if (!tgt || !tgt->enabled) {
        finishFailure(row, tr("Integration target is missing or disabled."), std::nullopt, true);
        return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(row.payloadJson.toUtf8());
    if (!doc.isObject()) {
        finishFailure(row, tr("Outbox payload is malformed."), std::nullopt, true);
        return;
    }
    if (tgt->kind == OutboxKind::Email) {
        deliverEmail(row, *tgt, doc.object());
    } else {
        deliverHttp(row, *tgt, doc.object());
    }
}

void OutboxWorker::deliverHttp(const storage::OutboxRow& row, const OutboxTarget& tgt,
                               const QJsonObject& payload) {
    if (keychain_ == nullptr) {
        finishFailure(row, tr("Keychain is unavailable."), std::nullopt, true);
        return;
    }
    QString err;
    QUrl destination;
    QByteArray body;
    QByteArray signature;

    if (tgt.kind == OutboxKind::Telegram) {
        const auto token = keychain_->getSecret(telegramTokenKey(tgt.id), &err);
        if (!token || token->isEmpty()) {
            finishFailure(row, tr("Telegram bot token missing from Keychain."), std::nullopt, true);
            return;
        }
        destination = options_.telegramApiOrigin;
        destination.setPath(QStringLiteral("/bot%1/sendMessage").arg(*token));
        body = telegramBody(payload, tgt.telegramChatId);
    } else {
        const auto urlStr = keychain_->getSecret(urlSecretKey(tgt.id), &err);
        if (!urlStr || urlStr->isEmpty()) {
            finishFailure(row, tr("Webhook URL missing from Keychain."), std::nullopt, true);
            return;
        }
        destination = QUrl(*urlStr);
        switch (tgt.kind) {
            case OutboxKind::Slack: body = slackBody(payload); break;
            case OutboxKind::Discord: body = discordBody(payload); break;
            case OutboxKind::Teams: body = teamsBody(payload); break;
            case OutboxKind::Webhook: {
                body = webhookBody(payload);
                const auto secret = keychain_->getSecret(signingSecretKey(tgt.id), &err);
                if (secret && !secret->isEmpty()) {
                    signature = webhookSignature(body, *secret);
                }
                break;
            }
            case OutboxKind::Telegram:
            case OutboxKind::Email:
                break;
        }
    }

    net::FetchRequest req;
    req.lane = net::FetchLane::Background;
    req.kind = FetchKind::Outbox;
    req.url = destination;
    req.method = QByteArrayLiteral("POST");
    req.postBody = body;
    req.extraHeaders.emplaceBack(QByteArrayLiteral("Content-Type"),
                                 QByteArrayLiteral("application/json"));
    if (!signature.isEmpty()) {
        req.extraHeaders.emplaceBack(QByteArrayLiteral("X-Tide-Signature-256"), signature);
    }
    req.maxRedirects = 0;
    req.hardTimeoutMs = 20'000;
    req.allowLocalhost =
        options_.allowLocalhostForTests
        || (tgt.allowLocalhost
            && settings_.value(QStringLiteral("network.allow_local_feeds")).toBool());

    // Never log the full destination URL or Telegram token — only the hostname!
    core::Logger::get("outbox")->debug("delivering outbox={} kind={} host={}", row.id,
                                       row.kind.toStdString(),
                                       destination.host().toStdString());

    fetcher_.fetch(std::move(req))
        .then(this, [this, alive = alive_, row, destination](const net::FetchResult& res) {
            if (!*alive) return;
            if (res.status == net::FetchStatus::Ok && res.httpStatus >= 200
                && res.httpStatus < 300) {
                finishSuccess(row.id, row.targetKey);
                return;
            }
            if (res.httpStatus == 429) {
                std::optional<qint64> retryAfter;
                if (res.retryAfterSeconds && *res.retryAfterSeconds > 0) {
                    retryAfter = std::clamp<qint64>(*res.retryAfterSeconds, kMinRetryAfterSecs,
                                                    kMaxRetryAfterSecs);
                }
                finishFailure(row, tr("Rate limited (HTTP 429)."), retryAfter, false);
                return;
            }
            const bool permanent =
                (res.httpStatus >= 400 && res.httpStatus < 500 && res.httpStatus != 429)
                || res.status == net::FetchStatus::BlockedUrl;
            const QString msg =
                res.httpStatus > 0
                    ? tr("HTTP %1").arg(res.httpStatus)
                    : (res.errorMessage.isEmpty()
                           ? tr("Delivery failed")
                           : sanitizeOutboxError(res.errorMessage, destination));
            finishFailure(row, msg, std::nullopt, permanent);
        });
}

void OutboxWorker::deliverEmail(const storage::OutboxRow& row, const OutboxTarget& tgt,
                                const QJsonObject& payload) {
    if (keychain_ == nullptr) {
        finishFailure(row, tr("Keychain is unavailable."), std::nullopt, true);
        return;
    }
    QString err;
    const auto user = keychain_->getSecret(smtpUserKey(tgt.id), &err).value_or(QString());
    const auto pass = keychain_->getSecret(smtpPasswordKey(tgt.id), &err).value_or(QString());

    net::MailContent content = mailContent(payload);
    content.from = tgt.smtpFrom;
    content.to = {tgt.smtpTo};
    content.date = options_.now();
    content.messageIdLocalPart = QStringLiteral("outbox-%1-%2").arg(row.id).arg(options_.now());
    const auto raw = net::composeMail(content);
    if (!raw || raw->isEmpty()) {
        finishFailure(row, tr("Invalid email envelope or content."), std::nullopt, true);
        return;
    }

    net::SmtpRequest req;
    req.host = tgt.smtpHost;
    req.port = tgt.smtpPort;
    req.security = tgt.smtpSecurity;
    req.username = user;
    req.password = pass;
    req.from = tgt.smtpFrom;
    req.to = {tgt.smtpTo};
    req.message = *raw;

    core::Logger::get("outbox")->debug("delivering outbox={} kind=email host={}", row.id,
                                       tgt.smtpHost.toStdString());

    auto* thread = new QThread;
    auto* session = new net::SmtpSession(options_.smtpOptions);
    session->moveToThread(thread);
    QPointer<OutboxWorker> self(this);

    connect(thread, &QThread::started, session,
            [self, alive = alive_, session, thread, req = std::move(req), row]() mutable {
                session->send(std::move(req))
                    .then(session,
                          [self, alive, session, thread, row](const net::SmtpResult& res) {
                              session->deleteLater();
                              thread->quit();
                              if (!self) return;
                              QMetaObject::invokeMethod(
                                  self,
                                  [self, alive, row, res] {
                                      if (!self || !*alive) return;
                                      if (res.status == net::SmtpStatus::Ok) {
                                          self->finishSuccess(row.id, row.targetKey);
                                      } else {
                                          const bool permanent =
                                              res.status == net::SmtpStatus::AuthError
                                              || res.status == net::SmtpStatus::Rejected
                                              || res.status == net::SmtpStatus::InvalidRequest
                                              || res.status == net::SmtpStatus::BlockedHost;
                                          self->finishFailure(
                                              row,
                                              res.errorMessage.isEmpty()
                                                  ? QString::fromLatin1(
                                                        net::smtpStatusName(res.status))
                                                  : res.errorMessage,
                                              std::nullopt, permanent);
                                      }
                                  },
                                  Qt::QueuedConnection);
                          });
            });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void OutboxWorker::finishSuccess(qint64 outboxId, const QString& targetId) {
    engine_
        .submit(storage::StoragePriority::Background,
                [outboxId](storage::StorageContext& ctx) {
                    storage::OutboxRepository repo(ctx.db);
                    repo.remove(outboxId);
                    return true;
                })
        .then(this, [this, alive = alive_, outboxId, targetId](bool) {
            if (!*alive) return;
            --inFlight_;
            emit delivered(outboxId, targetId);
            if (inFlight_ == 0 && running_) scheduleNext();
        });
}

void OutboxWorker::finishFailure(const storage::OutboxRow& row, const QString& error,
                                 std::optional<qint64> retryAfterSecs, bool permanent) {
    storage::OutboxRow updated = row;
    updated.attempts += 1;
    updated.lastError = error;
    const bool isDead = permanent || updated.attempts >= updated.maxAttempts;
    updated.dead = isDead;
    if (!isDead) {
        const qsizetype idx =
            std::min<qsizetype>(updated.attempts - 1, options_.backoffSeconds.size() - 1);
        const qint64 delay = retryAfterSecs
                                 ? *retryAfterSecs
                                 : (options_.backoffSeconds.isEmpty() ? 60
                                                                      : options_.backoffSeconds[idx]);
        updated.nextAttemptAt = options_.now() + delay;
    }

    engine_
        .submit(storage::StoragePriority::Background,
                [updated](storage::StorageContext& ctx) {
                    storage::OutboxRepository repo(ctx.db);
                    repo.recordFailure(updated);
                    return true;
                })
        .then(this, [this, alive = alive_, id = row.id, targetId = row.targetKey, isDead,
                     error](bool) {
            if (!*alive) return;
            --inFlight_;
            emit failedAttempt(id, targetId, isDead, error);
            if (inFlight_ == 0 && running_) scheduleNext();
        });
}

}  // namespace tide::services
