#include "services/outbox_payload.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMessageAuthenticationCode>
#include <QStringList>
#include <QTimeZone>
#include <QUrl>

#include <utility>

namespace tide::services {
namespace {

using storage::ExportArticle;

struct Item {
    QString title;
    QString url;     // Encoded http(s), or empty.
    QString source;  // "Feed · Author"
    QString text;
    QString publishedAt;  // ISO 8601, or empty.
};

constexpr int kMaxUrlLength = 1500;

QString webUrl(const QString& text) {
    const QUrl url(text);
    const bool web = url.isValid() && !url.host().isEmpty() &&
                     (url.scheme() == QLatin1String("http") ||
                      url.scheme() == QLatin1String("https"));
    if (!web) return {};
    QString encoded = QString::fromLatin1(url.toEncoded());
    // Slack ends the address of a link at a bar.
    encoded.replace(QLatin1Char('|'), QLatin1String("%7C"));
    return encoded.size() <= kMaxUrlLength ? encoded : QString();
}

QString isoDate(qint64 epochSeconds) {
    return QDateTime::fromSecsSinceEpoch(epochSeconds, QTimeZone::utc()).toString(Qt::ISODate);
}

// Escapes `text` and stops before the result exceeds `limit`. Cutting afterwards could leave half
// an escape sequence or half a surrogate pair.
template <typename Escape>
QString escaped(const QString& text, qsizetype limit, Escape escape) {
    QString out;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        QString piece;
        if (c.isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate()) {
            piece = text.mid(i++, 2);
        } else if (c.isSurrogate()) {
            piece = QChar::ReplacementCharacter;
        } else {
            piece = escape(c);
        }
        const bool last = i + 1 == text.size();
        if (out.size() + piece.size() + (last ? 0 : 1) > limit) return out + QChar(0x2026);
        out += piece;
    }
    return out;
}

QString plain(const QString& text, qsizetype limit) {
    return escaped(text, limit, [](QChar c) { return QString(c); });
}

// Slack mrkdwn. Escaping "<" is also what turns "<!channel>" into text.
QString slackText(const QString& text, qsizetype limit) {
    return escaped(text, limit, [](QChar c) {
        if (c == QLatin1Char('&')) return QStringLiteral("&amp;");
        if (c == QLatin1Char('<')) return QStringLiteral("&lt;");
        if (c == QLatin1Char('>')) return QStringLiteral("&gt;");
        return QString(c);
    });
}

// The Markdown of Discord and Teams.
QString markdownText(const QString& text, qsizetype limit) {
    static const QString kSpecial = QStringLiteral("\\*_~`|<>#[]()");
    return escaped(text, limit, [](QChar c) {
        return kSpecial.contains(c) ? QLatin1Char('\\') + QString(c) : QString(c);
    });
}

QString html(const QString& text, qsizetype limit) {
    return escaped(text, limit, [](QChar c) { return QString(c).toHtmlEscaped(); });
}

Item readItem(const QJsonObject& feed, const QJsonObject& article) {
    Item item;
    item.title = article.value(QLatin1String("title")).toString().simplified();
    if (item.title.isEmpty()) item.title = QStringLiteral("Untitled");
    item.url = webUrl(article.value(QLatin1String("url")).toString());
    item.source = feed.value(QLatin1String("title")).toString().simplified();
    const QString author = article.value(QLatin1String("author")).toString().simplified();
    if (!author.isEmpty() && author != item.source) {
        item.source += (item.source.isEmpty() ? QString() : QStringLiteral(" · ")) + author;
    }
    item.text = article.value(QLatin1String("text")).toString().simplified();
    item.publishedAt = article.value(QLatin1String("published_at")).toString();
    return item;
}

Item readItem(const QJsonObject& payload) {
    return readItem(payload.value(QLatin1String("feed")).toObject(),
                    payload.value(QLatin1String("article")).toObject());
}

QJsonObject feedJson(const ExportArticle& article) {
    return {{QStringLiteral("id"), article.feedId},
            {QStringLiteral("title"), article.feedTitle},
            {QStringLiteral("site_url"), webUrl(article.feedSiteUrl)}};
}

QJsonObject articleJson(const ExportArticle& article, int textLength) {
    return {{QStringLiteral("id"), article.id},
            {QStringLiteral("title"), article.title},
            {QStringLiteral("url"), webUrl(article.url)},
            {QStringLiteral("author"), article.author},
            {QStringLiteral("text"), plain(article.text, textLength)},
            {QStringLiteral("published_at"), isoDate(article.publishedAt)},
            {QStringLiteral("tags"), QJsonArray::fromStringList(article.tags)}};
}

QByteArray compact(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QString mailItemText(const Item& item, int textLimit) {
    QStringList lines{item.title};
    if (!item.source.isEmpty()) lines << item.source;
    if (!item.url.isEmpty()) lines << item.url;
    if (!item.text.isEmpty()) lines << QString() << plain(item.text, textLimit);
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString mailItemHtml(const Item& item, int textLimit) {
    QString title = html(item.title, 1000);
    if (!item.url.isEmpty()) {
        title = QStringLiteral("<a href=\"") + item.url.toHtmlEscaped() +
                QStringLiteral("\" style=\"color:#1a5fb4;text-decoration:none\">") + title +
                QStringLiteral("</a>");
    }
    QString out = QStringLiteral("<h2 style=\"font-size:17px;margin:24px 0 4px\">") + title +
                  QStringLiteral("</h2>\n");
    if (!item.source.isEmpty()) {
        out += QStringLiteral("<p style=\"color:#666;font-size:13px;margin:0 0 8px\">") +
               html(item.source, 1000) + QStringLiteral("</p>\n");
    }
    if (!item.text.isEmpty()) {
        out += QStringLiteral("<p style=\"margin:0\">") + html(item.text, textLimit) +
               QStringLiteral("</p>\n");
    }
    return out;
}

QString mailPage(const QString& body) {
    return QStringLiteral(
               "<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\"></head>\n"
               "<body style=\"font-family:-apple-system,'Segoe UI',sans-serif;font-size:15px;"
               "line-height:1.5;max-width:640px;margin:0 auto;padding:16px\">\n") +
           body + QStringLiteral("</body></html>\n");
}

const QVector<std::pair<OutboxKind, QString>>& kindNames() {
    static const QVector<std::pair<OutboxKind, QString>> names{
        {OutboxKind::Slack, QStringLiteral("slack")},
        {OutboxKind::Discord, QStringLiteral("discord")},
        {OutboxKind::Teams, QStringLiteral("teams")},
        {OutboxKind::Webhook, QStringLiteral("webhook")},
        {OutboxKind::Telegram, QStringLiteral("telegram")},
        {OutboxKind::Email, QStringLiteral("email")}};
    return names;
}

}  // namespace

QString outboxKindName(OutboxKind kind) {
    for (const auto& [value, name] : kindNames()) {
        if (value == kind) return name;
    }
    return {};
}

std::optional<OutboxKind> outboxKindFromName(const QString& name) {
    for (const auto& [value, known] : kindNames()) {
        if (known == name) return value;
    }
    return std::nullopt;
}

QJsonObject articlePayload(const ExportArticle& article) {
    return {{QStringLiteral("event"), QStringLiteral("article")},
            {QStringLiteral("feed"), feedJson(article)},
            {QStringLiteral("article"), articleJson(article, kPayloadTextLength)}};
}

QJsonObject digestPayload(const QVector<ExportArticle>& articles, bool weekly) {
    QJsonArray items;
    for (const ExportArticle& article : articles) {
        QJsonObject item = articleJson(article, 300);
        item.insert(QStringLiteral("feed"), feedJson(article));
        items.append(item);
    }
    return {{QStringLiteral("event"), QStringLiteral("digest")},
            {QStringLiteral("period"),
             weekly ? QStringLiteral("weekly") : QStringLiteral("daily")},
            {QStringLiteral("articles"), items}};
}

QJsonObject testPayload() {
    return {{QStringLiteral("event"), QStringLiteral("test")},
            {QStringLiteral("feed"), QJsonObject{{QStringLiteral("title"), QStringLiteral("Tide")}}},
            {QStringLiteral("article"),
             QJsonObject{{QStringLiteral("title"), QStringLiteral("Test message from Tide")},
                         {QStringLiteral("text"),
                          QStringLiteral("If you can read this, the integration works.")}}}};
}

QByteArray slackBody(const QJsonObject& payload) {
    const Item item = readItem(payload);
    const QString title = slackText(item.title, 1000);
    const QString heading =
        item.url.isEmpty() ? QLatin1Char('*') + title + QLatin1Char('*')
                           : QLatin1String("*<") + slackText(item.url, 1900) + QLatin1Char('|') +
                                 title + QLatin1String(">*");
    const auto text = [](const QString& content) {
        return QJsonObject{{QStringLiteral("type"), QStringLiteral("mrkdwn")},
                           {QStringLiteral("text"), content}};
    };
    const auto section = [&text](const QString& content) {
        return QJsonObject{{QStringLiteral("type"), QStringLiteral("section")},
                           {QStringLiteral("text"), text(content)}};
    };
    QJsonArray blocks{section(heading)};
    if (!item.text.isEmpty()) blocks.append(section(slackText(item.text, 2000)));
    if (!item.source.isEmpty()) {
        blocks.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("context")},
                                  {QStringLiteral("elements"),
                                   QJsonArray{text(slackText(item.source, 1000))}}});
    }
    return compact({{QStringLiteral("text"), title}, {QStringLiteral("blocks"), blocks}});
}

QByteArray discordBody(const QJsonObject& payload) {
    const Item item = readItem(payload);
    QJsonObject embed{{QStringLiteral("title"), markdownText(item.title, 256)},
                      {QStringLiteral("description"), markdownText(item.text, 2000)}};
    if (!item.url.isEmpty()) embed.insert(QStringLiteral("url"), item.url);
    if (!item.source.isEmpty()) {
        embed.insert(QStringLiteral("footer"),
                     QJsonObject{{QStringLiteral("text"), plain(item.source, 500)}});
    }
    if (!item.publishedAt.isEmpty()) embed.insert(QStringLiteral("timestamp"), item.publishedAt);
    return compact({{QStringLiteral("content"), QString()},
                    {QStringLiteral("embeds"), QJsonArray{embed}},
                    // Content can say "@everyone"; this keeps it from meaning it.
                    {QStringLiteral("allowed_mentions"),
                     QJsonObject{{QStringLiteral("parse"), QJsonArray()}}}});
}

QByteArray teamsBody(const QJsonObject& payload) {
    const Item item = readItem(payload);
    const auto block = [](const QString& text) {
        return QJsonObject{{QStringLiteral("type"), QStringLiteral("TextBlock")},
                           {QStringLiteral("text"), text},
                           {QStringLiteral("wrap"), true}};
    };
    QJsonObject title = block(markdownText(item.title, 1000));
    title.insert(QStringLiteral("weight"), QStringLiteral("Bolder"));
    title.insert(QStringLiteral("size"), QStringLiteral("Medium"));
    QJsonArray body{title};
    if (!item.source.isEmpty()) {
        QJsonObject source = block(markdownText(item.source, 500));
        source.insert(QStringLiteral("isSubtle"), true);
        body.append(source);
    }
    if (!item.text.isEmpty()) body.append(block(markdownText(item.text, 2000)));

    QJsonObject card{
        {QStringLiteral("$schema"),
         QStringLiteral("http://adaptivecards.io/schemas/adaptive-card.json")},
        {QStringLiteral("type"), QStringLiteral("AdaptiveCard")},
        {QStringLiteral("version"), QStringLiteral("1.4")},
        {QStringLiteral("body"), body}};
    if (!item.url.isEmpty()) {
        card.insert(QStringLiteral("actions"),
                    QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("Action.OpenUrl")},
                                           {QStringLiteral("title"), QStringLiteral("Open article")},
                                           {QStringLiteral("url"), item.url}}});
    }
    const QJsonObject attachment{
        {QStringLiteral("contentType"), QStringLiteral("application/vnd.microsoft.card.adaptive")},
        {QStringLiteral("content"), card}};
    return compact({{QStringLiteral("type"), QStringLiteral("message")},
                    {QStringLiteral("attachments"), QJsonArray{attachment}}});
}

QByteArray telegramBody(const QJsonObject& payload, const QString& chatId) {
    const Item item = readItem(payload);
    // Telegram counts 4096 characters after it has read the markup, so these always fit.
    QString text = html(item.title, 1000);
    if (!item.url.isEmpty()) {
        text = QStringLiteral("<a href=\"") + item.url.toHtmlEscaped() + QStringLiteral("\">") +
               text + QStringLiteral("</a>");
    }
    text = QStringLiteral("<b>") + text + QStringLiteral("</b>");
    if (!item.source.isEmpty()) text += QLatin1Char('\n') + html(item.source, 500);
    if (!item.text.isEmpty()) text += QStringLiteral("\n\n") + html(item.text, 2000);
    return compact({{QStringLiteral("chat_id"), chatId},
                    {QStringLiteral("text"), text},
                    {QStringLiteral("parse_mode"), QStringLiteral("HTML")}});
}

QByteArray webhookBody(const QJsonObject& payload) { return compact(payload); }

QByteArray webhookSignature(const QByteArray& body, const QString& signingKey) {
    return "sha256=" + QMessageAuthenticationCode::hash(body, signingKey.toUtf8(),
                                                        QCryptographicHash::Sha256)
                           .toHex();
}

net::MailContent mailContent(const QJsonObject& payload) {
    net::MailContent mail;
    mail.fromName = QStringLiteral("Tide");
    if (payload.value(QLatin1String("event")).toString() != QLatin1String("digest")) {
        const Item item = readItem(payload);
        mail.subject = plain(item.title, 200);
        mail.text = mailItemText(item, kPayloadTextLength);
        mail.html = mailPage(mailItemHtml(item, 5 * kPayloadTextLength));
        return mail;
    }

    const QJsonArray articles = payload.value(QLatin1String("articles")).toArray();
    const bool weekly =
        payload.value(QLatin1String("period")).toString() == QLatin1String("weekly");
    mail.subject = (weekly ? QStringLiteral("Your weekly digest: %1")
                           : QStringLiteral("Your daily digest: %1"))
                       .arg(articles.size() == 1
                                ? QStringLiteral("1 article")
                                : QStringLiteral("%1 articles").arg(articles.size()));
    QStringList texts;
    QString body;
    for (const QJsonValue& value : articles) {
        const QJsonObject article = value.toObject();
        const Item item = readItem(article.value(QLatin1String("feed")).toObject(), article);
        texts << mailItemText(item, 300);
        body += mailItemHtml(item, 1500);
    }
    mail.text = texts.join(QStringLiteral("\n----\n\n"));
    mail.html = mailPage(body);
    return mail;
}

}  // namespace tide::services
