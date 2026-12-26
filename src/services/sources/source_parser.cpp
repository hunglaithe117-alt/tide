#include "services/sources/source_parser.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>

#include <algorithm>

#include "core/date_parser.h"
#include "core/guid.h"
#include "core/ics_parser.h"
#include "core/mime_decoder.h"
#include "core/scrape_dom.h"
#include "core/scrape_rules.h"
#include "services/sources/http_source.h"

namespace tide::services {
namespace {

void applyFloor(ParsedFeed& feed, SourceKind kind) {
    const int floor = minPollMinutes(kind);
    if (floor > 0 && (!feed.ttlMinutes || *feed.ttlMinutes < floor)) {
        feed.ttlMinutes = floor;
    }
}

QString firstLineTitle(const QString& text, const QString& fallback) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) return fallback;
    const qsizetype newline = trimmed.indexOf(QLatin1Char('\n'));
    QString line = (newline >= 0 ? trimmed.left(newline) : trimmed).simplified();
    if (line.size() > 120) line = line.left(119).trimmed() + QChar(0x2026);
    return line.isEmpty() ? fallback : line;
}

ParsedSource parseDocument(const Feed& feed, const net::FetchResult& response, qint64 fetchedAt) {
    ParsedSource out;
    HttpMeta meta;
    meta.finalUrl = response.finalUrl.isValid() ? response.finalUrl : QUrl(feed.url);
    meta.contentType = response.contentType;
    meta.fetchedAt = fetchedAt;

    const QByteArray body = response.body ? *response.body : QByteArray();
    ParseResult parsed = core::parseFeedDocument(body, meta);
    if (!parsed.ok) {
        out.outcome = SourceOutcome::Unusable;
        out.error = parsed.error.isEmpty()
                        ? SourceText::tr("The response is not a recognised feed.")
                        : parsed.error;
        return out;
    }
    out.outcome = SourceOutcome::Ok;
    out.format = parsed.format;
    out.feed = std::move(parsed.feed);
    applyFloor(out.feed, feed.sourceKind);
    return out;
}

// Mastodon posts have no title, so without one every row of the list would read "Untitled".
ParsedSource parseMastodon(const Feed& feed, const net::FetchResult& response, qint64 fetchedAt) {
    ParsedSource out = parseDocument(feed, response, fetchedAt);
    for (ParsedItem& item : out.feed.items) {
        if (item.title.trimmed().isEmpty()) {
            item.title = firstLineTitle(item.summary, SourceText::tr("Mastodon post"));
        }
    }
    return out;
}

// A post's text as HTML. Bluesky shortens long addresses in the text and lists the full ones in
// "facets", by their position in UTF-8 bytes.
QString blueskyText(const QString& text, const QJsonArray& facets) {
    struct Link {
        qsizetype start = 0;
        qsizetype end = 0;
        QUrl url;
    };
    const QByteArray utf8 = text.toUtf8();
    QVector<Link> links;
    for (const QJsonValue& value : facets) {
        const QJsonObject facet = value.toObject();
        const QJsonObject index = facet.value(QLatin1String("index")).toObject();
        const QJsonArray features = facet.value(QLatin1String("features")).toArray();
        for (const QJsonValue& feature : features) {
            const QUrl url(feature.toObject().value(QLatin1String("uri")).toString());
            if (url.scheme() != QLatin1String("https") && url.scheme() != QLatin1String("http")) {
                continue;
            }
            links.append({index.value(QLatin1String("byteStart")).toInteger(-1),
                          index.value(QLatin1String("byteEnd")).toInteger(-1), url});
        }
    }
    std::sort(links.begin(), links.end(),
              [](const Link& a, const Link& b) { return a.start < b.start; });

    const auto escaped = [&utf8](qsizetype from, qsizetype to) {
        QString part = QString::fromUtf8(utf8.mid(from, to - from)).toHtmlEscaped();
        part.replace(QLatin1String("\n"), QLatin1String("<br>"));
        return part;
    };
    QString html;
    qsizetype done = 0;
    for (const Link& link : std::as_const(links)) {
        if (link.start < done || link.end <= link.start || link.end > utf8.size()) continue;
        html += escaped(done, link.start);
        html += QStringLiteral("<a href=\"%1\">%2</a>")
                    .arg(link.url.toString(QUrl::FullyEncoded).toHtmlEscaped(),
                         escaped(link.start, link.end));
        done = link.end;
    }
    return html + escaped(done, utf8.size());
}

ParsedSource parseBluesky(const Feed& feed, const net::FetchResult& response, qint64 fetchedAt) {
    const QByteArray body = response.body ? *response.body : QByteArray();
    const QByteArray trimmed = body.trimmed();
    if (!trimmed.startsWith('{')) {
        return parseDocument(feed, response, fetchedAt);
    }

    const QJsonDocument doc = QJsonDocument::fromJson(trimmed);
    if (!doc.isObject()) {
        return parseDocument(feed, response, fetchedAt);
    }
    const QJsonObject root = doc.object();
    if (!root.contains(QLatin1String("feed")) || !root.value(QLatin1String("feed")).isArray()) {
        if (root.contains(QLatin1String("version")) && root.contains(QLatin1String("items"))) {
            return parseDocument(feed, response, fetchedAt);
        }
        ParsedSource out;
        out.outcome = SourceOutcome::FormatChanged;
        out.error = SourceText::tr("Bluesky returned an unexpected response format.");
        return out;
    }

    ParsedSource out;
    out.outcome = SourceOutcome::Ok;
    out.format = QStringLiteral("bluesky");
    const QJsonArray entries = root.value(QLatin1String("feed")).toArray();

    QString authorHandle;
    QString authorDisplay;
    for (const QJsonValue& entryValue : entries) {
        const QJsonObject post = entryValue.toObject().value(QLatin1String("post")).toObject();
        const QString uri = post.value(QLatin1String("uri")).toString();
        const QJsonObject author = post.value(QLatin1String("author")).toObject();
        const QString handle = author.value(QLatin1String("handle")).toString();
        const QString display = author.value(QLatin1String("displayName")).toString();
        if (authorHandle.isEmpty() && !handle.isEmpty()) authorHandle = handle;
        if (authorDisplay.isEmpty() && !display.isEmpty()) authorDisplay = display;

        const QJsonObject record = post.value(QLatin1String("record")).toObject();
        const QString text = record.value(QLatin1String("text")).toString();
        // The server's time, when it gives one: `createdAt` is whatever the author's app wrote.
        const QString indexedAt = post.value(QLatin1String("indexedAt")).toString();
        const QString createdAt =
            indexedAt.isEmpty() ? record.value(QLatin1String("createdAt")).toString() : indexedAt;

        const qsizetype slash = uri.lastIndexOf(QLatin1Char('/'));
        const QString rkey = slash >= 0 ? uri.mid(slash + 1) : QString();
        const QUrl postUrl = (!handle.isEmpty() && !rkey.isEmpty())
                                 ? QUrl(QStringLiteral("https://bsky.app/profile/%1/post/%2")
                                            .arg(handle, rkey))
                                 : QUrl();

        QString html;
        if (!text.trimmed().isEmpty()) {
            html += QStringLiteral("<p>%1</p>")
                        .arg(blueskyText(text, record.value(QLatin1String("facets")).toArray()));
        }
        QVector<ParsedEnclosure> pictures;

        const QJsonObject embed = post.value(QLatin1String("embed")).toObject();
        const QJsonArray images = embed.value(QLatin1String("images")).toArray();
        for (const QJsonValue& imgVal : images) {
            const QJsonObject imgObj = imgVal.toObject();
            const QUrl fullsize(imgObj.value(QLatin1String("fullsize")).toString());
            const QString alt = imgObj.value(QLatin1String("alt")).toString();
            html += imageHtml(fullsize, postUrl, alt);
            if (!fullsize.isEmpty()) {
                pictures.append({fullsize, QStringLiteral("image/*"), -1, alt});
            }
        }

        ParsedItem item;
        item.url = postUrl;
        item.title = firstLineTitle(text, SourceText::tr("Bluesky post"));
        item.author = display.isEmpty() ? handle : display;
        item.summary = text.simplified().left(240);
        item.html = html;
        item.enclosures = std::move(pictures);
        qint64 rawDate = 0;
        if (const auto ts = core::parseFeedDate(createdAt)) {
            rawDate = *ts;
            item.publishedAt = std::min(*ts, fetchedAt);
            item.hasParsedDate = true;
        }
        item.guid = core::articleGuid(uri, postUrl, item.title, item.author, item.hasParsedDate,
                                      rawDate);
        out.feed.items.append(std::move(item));
    }

    if (!authorDisplay.isEmpty()) {
        out.feed.title = authorDisplay;
    } else if (!authorHandle.isEmpty()) {
        out.feed.title = QLatin1Char('@') + authorHandle;
    }
    if (!authorHandle.isEmpty()) {
        out.feed.siteUrl = QUrl(QStringLiteral("https://bsky.app/profile/%1").arg(authorHandle));
    }
    applyFloor(out.feed, SourceKind::Bluesky);
    return out;
}

ParsedSource parseTelegram(const Feed& feed, const net::FetchResult& response, qint64 fetchedAt) {
    ParsedSource out;
    const QByteArray body = response.body ? *response.body : QByteArray();
    const QUrl pageUrl = response.finalUrl.isValid() ? response.finalUrl : QUrl(feed.url);
    const core::ScrapeDocument doc(body, response.contentType, pageUrl);
    if (!doc.isUsable()) {
        out.outcome = SourceOutcome::Unusable;
        out.error = SourceText::tr("The Telegram page could not be read.");
        return out;
    }

    const core::ScrapeNode headerTitle = doc.first(QStringLiteral(".tgme_channel_info_header_title"));
    const QVector<core::ScrapeNode> messages = doc.all(QStringLiteral(".tgme_widget_message"));
    if (messages.isEmpty() && headerTitle.isNull()) {
        out.outcome = SourceOutcome::FormatChanged;
        out.error = SourceText::tr(
            "Telegram's public channel preview was not found on this page. The channel may be "
            "private or Telegram's layout may have changed.");
        return out;
    }

    out.outcome = SourceOutcome::Ok;
    out.format = QStringLiteral("telegram");
    out.feed.title = headerTitle.isNull() ? doc.title() : headerTitle.text();
    out.feed.siteUrl = pageUrl;

    static const QRegularExpression bgUrlRe(
        QStringLiteral("background-image\\s*:\\s*url\\(['\"]?([^'\")]+)['\"]?\\)"));

    // Telegram renders oldest-to-newest on the page; collect newest-first to match FeedParser.
    for (qsizetype i = messages.size() - 1; i >= 0; --i) {
        const core::ScrapeNode& msg = messages.at(i);
        const QString postId = msg.attribute("data-post").trimmed();
        const core::ScrapeNode textNode = doc.first(QStringLiteral(".tgme_widget_message_text"), msg);
        const QString plainText = textNode.multilineText();
        QString html = textNode.isNull() ? QString() : textNode.innerHtml();

        const QUrl postUrl = !postId.isEmpty()
                                 ? doc.resolve(QLatin1Char('/') + postId)
                                 : doc.resolve(doc.first(QStringLiteral("a.tgme_widget_message_date"), msg)
                                                   .attribute("href"));

        // Photos, and the still picture of a video.
        QVector<ParsedEnclosure> pictures;
        for (const char* selector :
             {".tgme_widget_message_photo_wrap", ".tgme_widget_message_video_thumb"}) {
            const QVector<core::ScrapeNode> thumbnails =
                doc.all(QString::fromLatin1(selector), msg, 10);
            for (const core::ScrapeNode& thumbnail : thumbnails) {
                const auto match = bgUrlRe.match(thumbnail.attribute("style"));
                if (!match.hasMatch()) continue;
                const QUrl image = doc.resolve(match.captured(1));
                if (image.isEmpty()) continue;
                html += imageHtml(image, postUrl);
                pictures.append({image, QStringLiteral("image/*"), -1, {}});
            }
        }

        if (plainText.isEmpty() && html.isEmpty()) continue;

        ParsedItem item;
        item.url = postUrl;
        item.title = firstLineTitle(plainText, SourceText::tr("Telegram post"));
        item.author = out.feed.title;
        item.summary = plainText.simplified().left(240);
        item.html = html;
        item.enclosures = std::move(pictures);

        const core::ScrapeNode timeNode = doc.first(QStringLiteral("time"), msg);
        const QString dt = timeNode.attribute("datetime");
        qint64 rawDate = 0;
        if (const auto ts = core::parseFeedDate(dt)) {
            rawDate = *ts;
            item.publishedAt = std::min(*ts, fetchedAt);
            item.hasParsedDate = true;
        }
        const QString pubGuid =
            postId.isEmpty()
                ? QString()
                : QStringLiteral("tg-") + QString(postId).replace(u'/', u'-');
        item.guid = core::articleGuid(pubGuid, postUrl, item.title, item.author,
                                      item.hasParsedDate, rawDate);
        out.feed.items.append(std::move(item));
    }

    applyFloor(out.feed, SourceKind::Telegram);
    return out;
}

ParsedSource parseHtmlScrape(const Feed& feed, const net::FetchResult& response, qint64 fetchedAt) {
    ParsedSource out;
    const auto cfg = configObject(feed.sourceConfigJson);
    if (!cfg) {
        out.outcome = SourceOutcome::Unusable;
        out.error = SourceText::tr("The scrape settings for this feed are damaged.");
        return out;
    }

    core::ScrapeRules rules;
    rules.item = cfg->value(QLatin1String("item")).toString().trimmed();
    rules.title = cfg->value(QLatin1String("title")).toString().trimmed();
    rules.link = cfg->value(QLatin1String("link")).toString().trimmed();
    rules.summary = cfg->value(QLatin1String("summary")).toString().trimmed();
    rules.date = cfg->value(QLatin1String("date")).toString().trimmed();
    rules.image = cfg->value(QLatin1String("image")).toString().trimmed();
    rules.dateFormat = cfg->value(QLatin1String("dateFormat")).toString().trimmed();

    HttpMeta meta;
    meta.finalUrl = response.finalUrl.isValid() ? response.finalUrl : QUrl(feed.url);
    meta.contentType = response.contentType;
    meta.fetchedAt = fetchedAt;

    const QByteArray body = response.body ? *response.body : QByteArray();
    core::ScrapeResult scraped = core::scrapePage(body, rules, meta);
    switch (scraped.status) {
        case core::ScrapeResult::Status::Ok:
            out.outcome = SourceOutcome::Ok;
            out.format = QStringLiteral("html_scrape");
            out.feed = std::move(scraped.feed);
            applyFloor(out.feed, SourceKind::HtmlScrape);
            return out;
        case core::ScrapeResult::Status::NoMatch:
            out.outcome = SourceOutcome::FormatChanged;
            out.error = SourceText::tr(
                "The item selector matched nothing on this page. The site's layout may have changed.");
            return out;
        case core::ScrapeResult::Status::NoContent:
            out.outcome = SourceOutcome::FormatChanged;
            out.error = SourceText::tr(
                "Matches were found on this page, but none had a title or link.");
            return out;
        case core::ScrapeResult::Status::InvalidSelector:
            out.outcome = SourceOutcome::Unusable;
            out.error = SourceText::tr("The CSS selector for '%1' is not valid.")
                            .arg(scraped.invalidField);
            return out;
        case core::ScrapeResult::Status::UnusablePage:
            out.outcome = SourceOutcome::Unusable;
            out.error = SourceText::tr("The web page could not be parsed.");
            return out;
    }
    return out;
}

ParsedSource parseImap(const Feed& feed, const net::FetchResult& response, qint64 fetchedAt) {
    ParsedSource out;
    const QByteArray body = response.body ? *response.body : QByteArray();
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (!doc.isObject()) {
        out.outcome = SourceOutcome::Unusable;
        out.error = SourceText::tr("The mailbox batch could not be read.");
        return out;
    }
    const QJsonObject root = doc.object();
    const quint32 uidValidity =
        static_cast<quint32>(root.value(QLatin1String("uidValidity")).toInteger(0));
    const quint32 lastUid =
        static_cast<quint32>(root.value(QLatin1String("lastUid")).toInteger(0));
    const QJsonArray messages = root.value(QLatin1String("messages")).toArray();

    QJsonObject cfg = configObject(feed.sourceConfigJson).value_or(QJsonObject{});
    cfg.insert(QStringLiteral("uidValidity"), static_cast<qint64>(uidValidity));
    cfg.insert(QStringLiteral("lastUid"), static_cast<qint64>(lastUid));
    out.updatedConfigJson = configText(cfg);

    out.outcome = SourceOutcome::Ok;
    out.format = QStringLiteral("imap");
    const QString mailbox = cfg.value(QLatin1String("mailbox")).toString(QStringLiteral("INBOX"));
    out.feed.title = feed.title.isEmpty() ? mailbox : feed.title;

    // Input messages are oldest-first; ParsedFeed expects newest-first.
    for (qsizetype i = messages.size() - 1; i >= 0; --i) {
        const QJsonObject msgObj = messages.at(i).toObject();
        const quint32 uid = static_cast<quint32>(msgObj.value(QLatin1String("uid")).toInteger(0));
        const QByteArray raw =
            QByteArray::fromBase64(msgObj.value(QLatin1String("rawBase64")).toString().toLatin1());
        const core::MimeMessage decoded = core::MimeDecoder::decode(raw);

        ParsedItem item;
        item.guid = !decoded.messageId.isEmpty()
                        ? (QStringLiteral("imap:msgid:") + decoded.messageId)
                        : QStringLiteral("imap:%1:%2").arg(uidValidity).arg(uid);
        item.title = decoded.subject.isEmpty() ? SourceText::tr("(No subject)") : decoded.subject;
        item.author = !decoded.fromName.isEmpty() ? decoded.fromName : decoded.fromAddress;
        item.html = decoded.html;
        if (decoded.hasDate) {
            item.publishedAt = std::min(decoded.date, fetchedAt);
            item.hasParsedDate = true;
        }
        out.feed.items.append(std::move(item));
    }

    applyFloor(out.feed, SourceKind::Imap);
    return out;
}

}  // namespace

int minPollMinutes(SourceKind kind) {
    switch (kind) {
        case SourceKind::Telegram:
        case SourceKind::HtmlScrape:
        case SourceKind::Imap:
        case SourceKind::YouTube:
        case SourceKind::Mastodon:
        case SourceKind::Bluesky:
            return 15;
        case SourceKind::GoogleNews:
            return 30;
        case SourceKind::Rss:
            return 0;
    }
    return 0;
}

ParsedSource parseSource(const Feed& feed, const net::FetchResult& response, qint64 fetchedAt) {
    switch (feed.sourceKind) {
        case SourceKind::Rss:
        case SourceKind::YouTube:
        case SourceKind::GoogleNews:
            return parseDocument(feed, response, fetchedAt);
        case SourceKind::Mastodon:
            return parseMastodon(feed, response, fetchedAt);
        case SourceKind::Bluesky:
            return parseBluesky(feed, response, fetchedAt);
        case SourceKind::Telegram:
            return parseTelegram(feed, response, fetchedAt);
        case SourceKind::HtmlScrape:
            return parseHtmlScrape(feed, response, fetchedAt);
        case SourceKind::Imap:
            return parseImap(feed, response, fetchedAt);
    }
    return parseDocument(feed, response, fetchedAt);
}

}  // namespace tide::services
