#include "services/opml_document.h"

#include <QDateTime>
#include <QHash>
#include <QLatin1String>
#include <QLocale>
#include <QTimeZone>
#include <QUrl>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <algorithm>
#include <vector>

#include "core/types.h"
#include "core/url.h"

namespace tide::services {
namespace {

constexpr qsizetype kMaxSchemeShown = 20;

// Exporters disagree on the case of "xmlUrl".
QString attributeOf(const QXmlStreamAttributes& attributes, QLatin1String name) {
    for (const QXmlStreamAttribute& attribute : attributes) {
        if (attribute.qualifiedName().compare(name, Qt::CaseInsensitive) == 0) {
            return attribute.value().toString().trimmed();
        }
    }
    return QString();
}

// Empty when `text` is a usable feed URL. Rewrites `text` to its encoded form when it only parses
// leniently (a raw space or accent), because the canonical key needs a strict URL.
QString checkFeedUrl(QString* text) {
    if (text->isEmpty()) return QStringLiteral("missing feed URL");
    if (!core::canonicalUrlKey(*text).isEmpty()) return QString();

    const QUrl url(*text, QUrl::TolerantMode);
    const QString scheme = url.scheme().toLower();
    if (url.isValid() && !scheme.isEmpty() && scheme != QLatin1String("http") &&
        scheme != QLatin1String("https")) {
        return QStringLiteral("invalid scheme '%1:'").arg(scheme.left(kMaxSchemeShown));
    }
    const QString encoded = url.toString(QUrl::FullyEncoded);
    if (!url.isValid() || core::canonicalUrlKey(encoded).isEmpty()) {
        return QStringLiteral("invalid URL");
    }
    *text = encoded;
    return QString();
}

QString tooDeepReason() {
    return QStringLiteral("folders are nested more than %1 levels deep").arg(core::kMaxFolderDepth);
}

struct OpenOutline {
    int folder = -1;
    int depth = 0;  // Number of folders from the top level down to this one.
    QStringList path;
    bool tooDeep = false;
};

void addFeed(OpmlFeed feed, const OpenOutline& parent, OpmlParseResult* result) {
    QString reason = checkFeedUrl(&feed.url);
    if (reason.isEmpty() && parent.tooDeep) reason = tooDeepReason();
    if (feed.title.isEmpty()) feed.title = feed.url;
    if (!reason.isEmpty()) {
        result->failures.append(
            OpmlFailure{feed.title, feed.url, reason, feed.customTitle, feed.siteUrl, parent.path});
        return;
    }
    feed.folder = parent.folder;
    result->document.feeds.append(feed);
}

OpenOutline openFolder(const QString& name, const OpenOutline& parent, OpmlParseResult* result) {
    if (parent.tooDeep || parent.depth >= core::kMaxFolderDepth) {
        // The path stops at the deepest folder allowed, which is where a retry puts the feed.
        OpenOutline refused = parent;
        refused.tooDeep = true;
        return refused;
    }
    result->document.folders.append(OpmlFolder{parent.folder, name});
    OpenOutline folder;
    folder.folder = static_cast<int>(result->document.folders.size()) - 1;
    folder.depth = parent.depth + 1;
    folder.path = parent.path;
    folder.path.append(name);
    return folder;
}

// An outline of one of these types without a URL is a damaged feed; without one of them it is a
// folder, whatever else `type` says.
bool isFeedType(const QString& type) {
    static const QStringList types{QStringLiteral("rss"), QStringLiteral("atom"),
                                   QStringLiteral("rdf"), QStringLiteral("link"),
                                   QStringLiteral("include")};
    return types.contains(type, Qt::CaseInsensitive);
}

OpenOutline readOutline(const QXmlStreamAttributes& attributes, const OpenOutline& parent,
                        OpmlParseResult* result) {
    const QString text = attributeOf(attributes, QLatin1String("text"));
    const QString title = attributeOf(attributes, QLatin1String("title"));
    const QString type = attributeOf(attributes, QLatin1String("type"));
    const QString url = attributeOf(attributes, QLatin1String("xmlUrl"));

    if (url.isEmpty() && !isFeedType(type)) {
        const QString name = text.isEmpty() ? title : text;
        return openFolder(name.isEmpty() ? QStringLiteral("Untitled folder") : name, parent,
                          result);
    }

    // OPML shows `text` and keeps the publisher's name in `title`, so a difference means the user
    // renamed the feed.
    OpmlFeed feed;
    feed.title = title.isEmpty() ? text : title;
    if (!text.isEmpty() && text != feed.title) feed.customTitle = text;
    feed.url = url;
    feed.siteUrl = attributeOf(attributes, QLatin1String("htmlUrl"));
    addFeed(feed, parent, result);
    // Outlines nested inside a feed belong to the folder around it.
    return parent;
}

OpmlParseResult failed(const QString& error) {
    OpmlParseResult result;
    result.error = error;
    return result;
}

// Removes what XML 1.0 cannot represent; the writer would otherwise produce a broken file.
QString xmlSafe(const QString& text) {
    QString safe;
    safe.reserve(text.size());
    for (qsizetype index = 0; index < text.size(); ++index) {
        const QChar character = text.at(index);
        if (character.isHighSurrogate() && index + 1 < text.size() &&
            text.at(index + 1).isLowSurrogate()) {
            safe.append(character);
            safe.append(text.at(++index));
            continue;
        }
        const char16_t code = character.unicode();
        const bool control = code < 0x20 && code != u'\t' && code != u'\n' && code != u'\r';
        if (control || character.isSurrogate() || code >= 0xFFFE) continue;
        safe.append(character);
    }
    return safe;
}

void writeFeed(QXmlStreamWriter& writer, const OpmlFeed& feed) {
    const QString title = xmlSafe(feed.title.isEmpty() ? feed.url : feed.title);
    const QString custom = xmlSafe(feed.customTitle);
    writer.writeEmptyElement(QStringLiteral("outline"));
    writer.writeAttribute(QStringLiteral("type"), QStringLiteral("rss"));
    writer.writeAttribute(QStringLiteral("text"), custom.isEmpty() ? title : custom);
    writer.writeAttribute(QStringLiteral("title"), title);
    writer.writeAttribute(QStringLiteral("xmlUrl"), xmlSafe(feed.url));
    if (!feed.siteUrl.isEmpty()) {
        writer.writeAttribute(QStringLiteral("htmlUrl"), xmlSafe(feed.siteUrl));
    }
}

}  // namespace

OpmlParseResult parseOpml(const QByteArray& bytes) {
    if (bytes.trimmed().isEmpty()) return failed(QStringLiteral("The file is empty"));
    if (bytes.size() > kMaxOpmlBytes) {
        return failed(QStringLiteral("The file is larger than 10 MB"));
    }

    QXmlStreamReader reader(bytes);
    // The lowest limit Qt accepts (it raises 0 to 1 and warns). Declared entities are refused
    // below.
    reader.setEntityExpansionLimit(1);

    OpmlParseResult result;
    // The first entry is the top level; there is one more for every open <outline>.
    std::vector<OpenOutline> open(1);
    bool isOpml = false;
    while (!reader.atEnd()) {
        const QXmlStreamReader::TokenType token = reader.readNext();
        if (token == QXmlStreamReader::DTD && !reader.entityDeclarations().isEmpty()) {
            // No exporter writes these; refusing them rules out expansion attacks.
            return failed(QStringLiteral("The file declares XML entities, which are not allowed"));
        }
        if (token == QXmlStreamReader::StartElement) {
            const QStringView name = reader.name();
            if (!isOpml) {
                if (name.compare(QLatin1String("opml"), Qt::CaseInsensitive) != 0) {
                    return failed(QStringLiteral("The file is not an OPML document"));
                }
                isOpml = true;
            } else if (name == QLatin1String("outline")) {
                open.push_back(readOutline(reader.attributes(), open.back(), &result));
            } else if (name == QLatin1String("title") && open.size() == 1) {
                result.document.title =
                    reader.readElementText(QXmlStreamReader::SkipChildElements).trimmed();
            }
        } else if (token == QXmlStreamReader::EndElement &&
                   reader.name() == QLatin1String("outline")) {
            open.pop_back();
        }
    }
    if (reader.hasError()) {
        // Nothing is kept: importing the part before the fault would look like a full import.
        return failed(
            QStringLiteral("The file is not valid XML (line %1)").arg(reader.lineNumber()));
    }
    return result;
}

OpmlParseResult opmlFromFailures(const QVector<OpmlFailure>& items) {
    OpmlParseResult result;
    QHash<QStringList, OpenOutline> known;
    for (const OpmlFailure& item : items) {
        OpenOutline folder;
        for (const QString& name : item.folderPath) {
            const QStringList path = QStringList(folder.path) << name;
            const auto existing = known.constFind(path);
            if (existing != known.constEnd()) {
                folder = *existing;
                continue;
            }
            folder = openFolder(name, folder, &result);
            if (folder.tooDeep) break;
            known.insert(path, folder);
        }
        OpmlFeed feed;
        feed.title = item.title.trimmed();
        feed.customTitle = item.customTitle.trimmed();
        feed.url = item.url.trimmed();
        feed.siteUrl = item.siteUrl.trimmed();
        addFeed(feed, folder, &result);
    }
    return result;
}

QByteArray serializeOpml(const OpmlDocument& document) {
    const int folderCount = static_cast<int>(document.folders.size());

    // Children by folder; index 0 is the top level and folder i is at i + 1.
    std::vector<std::vector<int>> childFolders(static_cast<std::size_t>(folderCount) + 1);
    std::vector<std::vector<const OpmlFeed*>> childFeeds(childFolders.size());
    const auto slot = [folderCount](int folder) {
        return folder >= 0 && folder < folderCount ? static_cast<std::size_t>(folder) + 1 : 0U;
    };
    for (int index = 0; index < folderCount; ++index) {
        // Trusting a parent that comes later could follow a cycle and never reach the top level.
        const int parent = document.folders.at(index).parent;
        childFolders[slot(parent < index ? parent : -1)].push_back(index);
    }
    for (const OpmlFeed& feed : document.feeds) childFeeds[slot(feed.folder)].push_back(&feed);

    QByteArray bytes;
    QXmlStreamWriter writer(&bytes);
    writer.setAutoFormatting(true);
    writer.setAutoFormattingIndent(2);
    writer.writeStartDocument();
    writer.writeStartElement(QStringLiteral("opml"));
    writer.writeAttribute(QStringLiteral("version"), QStringLiteral("2.0"));
    writer.writeStartElement(QStringLiteral("head"));
    writer.writeTextElement(QStringLiteral("title"), xmlSafe(document.title));
    if (document.createdAt > 0) {
        const QDateTime created =
            QDateTime::fromSecsSinceEpoch(document.createdAt, QTimeZone(QTimeZone::UTC));
        writer.writeTextElement(
            QStringLiteral("dateCreated"),
            QLocale::c().toString(created, QStringLiteral("ddd, dd MMM yyyy HH:mm:ss")) +
                QLatin1String(" GMT"));
    }
    writer.writeEndElement();
    writer.writeStartElement(QStringLiteral("body"));

    struct Level {
        std::size_t slot;
        std::size_t next;
    };
    std::vector<Level> stack{{0, 0}};
    while (!stack.empty()) {
        Level& level = stack.back();
        const std::vector<int>& children = childFolders[level.slot];
        if (level.next < children.size()) {
            const int folder = children[level.next++];
            const QString name = xmlSafe(document.folders.at(folder).name);
            writer.writeStartElement(QStringLiteral("outline"));
            writer.writeAttribute(QStringLiteral("text"), name);
            writer.writeAttribute(QStringLiteral("title"), name);
            stack.push_back({slot(folder), 0});
            continue;
        }
        for (const OpmlFeed* feed : childFeeds[level.slot]) writeFeed(writer, *feed);
        // Closes the folder, or <body> for the top level.
        writer.writeEndElement();
        stack.pop_back();
    }
    writer.writeEndDocument();
    return bytes;
}

}  // namespace tide::services
