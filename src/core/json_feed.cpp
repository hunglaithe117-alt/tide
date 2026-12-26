#include "core/json_feed.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1String>
#include <QSet>

#include <optional>

#include "core/feed_items.h"
#include "core/feed_parser.h"
#include "core/xml_text.h"
#include "core/xml_util.h"

namespace tide::core {
namespace {

// Ids are strings by the spec, but many generators write plain numbers.
QString stringOrNumber(const QJsonValue& value) {
    return value.isDouble() ? value.toVariant().toString() : value.toString();
}

// "authors" replaced "author" in version 1.1.
QString authorName(const QJsonObject& object) {
    const QString name = object.value(QLatin1String("authors"))
                             .toArray()
                             .at(0)
                             .toObject()
                             .value(QLatin1String("name"))
                             .toString();
    if (!name.trimmed().isEmpty()) return collapseWhitespace(name);
    return collapseWhitespace(
        object.value(QLatin1String("author")).toObject().value(QLatin1String("name")).toString());
}

QUrl firstUrl(const QJsonObject& object, const char* first, const char* second, const QUrl& base) {
    const QUrl url = xml::resolveWebUrl(object.value(QLatin1String(first)).toString(), base);
    if (!url.isEmpty()) return url;
    return xml::resolveWebUrl(object.value(QLatin1String(second)).toString(), base);
}

QString itemHtml(const QJsonObject& object) {
    QString html = object.value(QLatin1String("content_html")).toString();
    html.remove(QChar(u'\0'));
    if (!html.trimmed().isEmpty()) return html;
    return plainTextToHtml(object.value(QLatin1String("content_text")).toString());
}

QVector<ParsedEnclosure> attachments(const QJsonObject& object, const QUrl& base) {
    QVector<ParsedEnclosure> result;
    QSet<QUrl> seen;
    const QJsonArray entries = object.value(QLatin1String("attachments")).toArray();
    for (const QJsonValue& value : entries) {
        const QJsonObject entry = value.toObject();
        ParsedEnclosure enclosure;
        enclosure.url = xml::resolveWebUrl(entry.value(QLatin1String("url")).toString(), base);
        if (enclosure.url.isEmpty() || seen.contains(enclosure.url)) continue;
        seen.insert(enclosure.url);
        enclosure.mime = collapseWhitespace(entry.value(QLatin1String("mime_type")).toString());
        const qint64 size = entry.value(QLatin1String("size_in_bytes")).toInteger(-1);
        enclosure.byteLength = size > 0 ? size : -1;
        enclosure.title = collapseWhitespace(entry.value(QLatin1String("title")).toString());
        result.append(enclosure);
    }
    return result;
}

std::optional<qint64> itemDate(const QJsonObject& object) {
    return firstFeedDate({object.value(QLatin1String("date_published")).toString(),
                          object.value(QLatin1String("date_modified")).toString()});
}

}  // namespace

ParseResult parseJsonFeed(const QByteArray& body, const HttpMeta& meta) {
    ParseResult result;
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        result.error = QStringLiteral("Malformed JSON");
        return result;
    }
    const QJsonObject root = document.object();
    if (!root.value(QLatin1String("items")).isArray()) {
        result.error = QStringLiteral("JSON document is not a JSON Feed");
        return result;
    }

    const QUrl& base = meta.finalUrl;
    ParsedFeed& feed = result.feed;
    feed.title = collapseWhitespace(root.value(QLatin1String("title")).toString());
    feed.description = collapseWhitespace(root.value(QLatin1String("description")).toString());
    feed.siteUrl = xml::resolveWebUrl(root.value(QLatin1String("home_page_url")).toString(), base);
    feed.iconUrl = firstUrl(root, "icon", "favicon", base);
    const QString feedAuthor = authorName(root);

    const QJsonArray entries = root.value(QLatin1String("items")).toArray();
    QVector<std::optional<qint64>> dates;
    dates.reserve(entries.size());
    for (const QJsonValue& entry : entries) dates.append(itemDate(entry.toObject()));

    int clamped = 0;
    for (const qsizetype index : newestItems(dates, meta.fetchedAt)) {
        const QJsonObject entry = entries.at(index).toObject();
        ParsedItem item;
        item.guid = stringOrNumber(entry.value(QLatin1String("id"))).trimmed();
        item.url = firstUrl(entry, "url", "external_url", base);
        item.title = collapseWhitespace(entry.value(QLatin1String("title")).toString());
        item.html = itemHtml(entry);
        item.summary =
            collapseWhitespace(entry.value(QLatin1String("summary")).toString(), kMaxSummaryLength);
        item.enclosures = attachments(entry, base);
        if (!hasContent(item)) continue;
        item.author = authorName(entry);
        if (item.author.isEmpty()) item.author = feedAuthor;
        if (finishItem(&item, dates.at(index), meta.fetchedAt)) ++clamped;
        feed.items.append(item);
    }
    logClampedDates(clamped, meta);
    result.format = QStringLiteral("json1");
    result.ok = true;
    return result;
}

}  // namespace tide::core
