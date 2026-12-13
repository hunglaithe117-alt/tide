#include "core/log_redact.h"

#include <QByteArray>
#include <QChar>
#include <QLatin1Char>
#include <QLatin1String>
#include <QStringList>
#include <QUrl>

namespace tide::core {
namespace {

constexpr char kRedacted[] = "***";

// Query parameters whose value is a credential (01 §6). Compared against the decoded key,
// case-insensitively, and exactly: a parameter named "tokens" is pagination, not a secret.
bool isSensitiveParameter(const QString& decodedKey) {
    const QString key = decodedKey.toLower();
    return key == QLatin1String("token")
        || key == QLatin1String("key")
        || key == QLatin1String("sig")
        || key == QLatin1String("auth");
}

// 01 §6's "log only target_key + redacted host": for these services the URL path is the
// credential, so nothing but scheme and host may survive.
bool isWebhookUrl(const QUrl& url) {
    const QString host = url.host().toLower();
    const QString path = url.path();
    if (host == QLatin1String("hooks.slack.com")) return true;
    if (host == QLatin1String("discord.com") || host == QLatin1String("discordapp.com")
        || host == QLatin1String("canary.discord.com")
        || host == QLatin1String("ptb.discord.com")) {
        return path.startsWith(QLatin1String("/api/webhooks"), Qt::CaseInsensitive);
    }
    if (host.endsWith(QLatin1String(".webhook.office.com"))) return true;  // Teams connectors
    if (host == QLatin1String("outlook.office.com")) {
        return path.startsWith(QLatin1String("/webhook"), Qt::CaseInsensitive);
    }
    return host == QLatin1String("teams.microsoft.com");
}

// scheme://host[:port], with brackets restored around an IPv6 literal.
QString origin(const QUrl& url) {
    QString authority = url.host(QUrl::FullyEncoded);
    if (authority.contains(QLatin1Char(':')) && !authority.startsWith(QLatin1Char('['))) {
        authority = QLatin1Char('[') + authority + QLatin1Char(']');
    }
    if (url.port() != -1) {
        authority += QLatin1Char(':') + QString::number(url.port());
    }
    const QString scheme = url.scheme();
    if (scheme.isEmpty()) return authority;
    return scheme + QLatin1String("://") + authority;
}

// Serialises the query with each credential value replaced by `***`. Parsed from the encoded
// text rather than from QUrlQuery's item list, because that list cannot distinguish "?flag"
// from "?flag=" and the log line should keep the spelling the caller sent.
QString redactedQuery(const QUrl& url) {
    const QString encodedQuery = url.query(QUrl::FullyEncoded);
    if (encodedQuery.isEmpty()) return QString();

    QStringList parameters;
    const QStringList items = encodedQuery.split(QLatin1Char('&'));
    parameters.reserve(items.size());
    for (const QString& item : items) {
        const qsizetype equals = item.indexOf(QLatin1Char('='));
        if (equals < 0) {
            // No "=" means the parameter has no value at all; appending one would invent "flag=".
            parameters.append(item);
            continue;
        }
        const QString key = item.left(equals);
        if (isSensitiveParameter(QUrl::fromPercentEncoding(key.toUtf8()))) {
            parameters.append(key + QLatin1Char('=') + QLatin1String(kRedacted));
        } else {
            parameters.append(item);
        }
    }
    return parameters.join(QLatin1Char('&'));
}

}  // namespace

QString redactUrlForLog(const QUrl& url) {
    const QString base = origin(url);
    if (isWebhookUrl(url)) return base + QLatin1String("/***");

    QString redacted = base + url.path(QUrl::FullyEncoded);

    const QString query = redactedQuery(url);
    if (!query.isEmpty()) redacted += QLatin1Char('?') + query;

    // The fragment is dropped, not masked: it never travels to the server, and OAuth implicit
    // flows and confirmation links put their bearer token there (#access_token=...), so there
    // is no part of it worth keeping in the log.
    return redacted;
}

}  // namespace tide::core
