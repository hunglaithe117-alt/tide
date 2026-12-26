// What the app sends to the user's integrations, and how each service wants it written.
//
// Article content is hostile: it is escaped for the markup of each service, so that it can neither
// notify a channel nor disguise a link, and cut to the service's limits.
#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QVector>

#include <optional>

#include "net/smtp_message.h"
#include "storage/repositories/article_export_repository.h"

namespace tide::services {

enum class OutboxKind { Slack, Discord, Teams, Webhook, Telegram, Email };

// The name in `outbox.kind` and in the target list.
QString outboxKindName(OutboxKind kind);
std::optional<OutboxKind> outboxKindFromName(const QString& name);

// The longest text a payload keeps of an article.
inline constexpr int kPayloadTextLength = 2000;

// The queued content, independent of the service. {"event", "feed", "article"}, or for a digest
// {"event", "period", "articles"}. Leaves out the feed's own URL, which may hold a private token.
QJsonObject articlePayload(const storage::ExportArticle& article);
QJsonObject digestPayload(const QVector<storage::ExportArticle>& articles, bool weekly);
QJsonObject testPayload();

// Request bodies for one article or test payload.
QByteArray slackBody(const QJsonObject& payload);
QByteArray discordBody(const QJsonObject& payload);
QByteArray teamsBody(const QJsonObject& payload);
QByteArray telegramBody(const QJsonObject& payload, const QString& chatId);
QByteArray webhookBody(const QJsonObject& payload);

// "sha256=<hex>", the value of X-Tide-Signature-256.
QByteArray webhookSignature(const QByteArray& body, const QString& signingKey);

// Subject, text and HTML; any payload, digests included. The caller adds the addresses.
net::MailContent mailContent(const QJsonObject& payload);

}  // namespace tide::services
