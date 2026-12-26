#include "core/feed_parser.h"

#include <QLatin1String>
#include <QSet>
#include <QUtf8StringView>

#include <algorithm>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include "core/feed_items.h"
#include "core/json_feed.h"
#include "core/xml_text.h"
#include "core/xml_util.h"

namespace tide::core {
namespace {

using xml::EntityBudget;
using Node = const xmlNode*;

// ---- Element matching -------------------------------------------------------------------------

struct Namespace {
    const char* prefix;  // Conventional prefix, for feeds that forgot to declare it.
    const char* uri;
    const char* alternateUri;
};

constexpr Namespace kAtom{"atom", "http://www.w3.org/2005/Atom", "http://purl.org/atom/ns#"};
constexpr Namespace kDublinCore{"dc", "http://purl.org/dc/elements/1.1/",
                                "http://purl.org/dc/terms/"};
constexpr Namespace kContent{"content", "http://purl.org/rss/1.0/modules/content/", nullptr};
constexpr Namespace kMedia{"media", "http://search.yahoo.com/mrss/",
                           "http://search.yahoo.com/mrss"};
constexpr Namespace kSyndication{"sy", "http://purl.org/rss/1.0/modules/syndication/", nullptr};
constexpr Namespace kEnclosure{"enc", "http://purl.oclc.org/net/rss_2.0/enc#", nullptr};

bool hasUri(Node node, const Namespace& space) {
    const char* uri = reinterpret_cast<const char*>(node->ns->href);
    return uri != nullptr &&
           (qstrcmp(uri, space.uri) == 0 ||
            (space.alternateUri != nullptr && qstrcmp(uri, space.alternateUri) == 0));
}

bool isIn(Node node, const Namespace& space, const char* name) {
    if (node->type != XML_ELEMENT_NODE) return false;
    if (node->ns != nullptr) return xml::hasLocalName(node, name) && hasUri(node, space);
    // Recovery keeps an undeclared prefix as part of the element name.
    const QByteArray qualified = QByteArray(space.prefix) + ':' + name;
    return xml::hasLocalName(node, qualified.constData());
}

// RSS elements have no namespace or some default one, depending on the version and generator. What
// they never have is an extension's namespace: <media:title> is not the title.
bool isRss(Node node, const char* name) {
    if (!xml::hasLocalName(node, name)) return false;
    if (node->ns == nullptr) return true;
    const QLatin1String uri(reinterpret_cast<const char*>(node->ns->href));
    if (uri.startsWith(QLatin1String("http://purl.org/rss/1.0/"))) {
        return !uri.contains(QLatin1String("/modules/"));
    }
    if (uri.startsWith(QLatin1String("http://my.netscape.com/rdf/"))) return true;
    return node->ns->prefix == nullptr && !hasUri(node, kAtom) && !hasUri(node, kMedia) &&
           !hasUri(node, kDublinCore);
}

bool isAtom(Node node, const char* name) {
    if (!xml::hasLocalName(node, name)) return false;
    return node->ns == nullptr || hasUri(node, kAtom);
}

template <typename Predicate>
Node findChild(Node parent, Predicate&& matches) {
    for (Node child = parent->children; child != nullptr; child = child->next) {
        if (matches(child)) return child;
    }
    return nullptr;
}

Node rssChild(Node parent, const char* name) {
    return findChild(parent, [&](Node node) { return isRss(node, name); });
}
Node atomChild(Node parent, const char* name) {
    return findChild(parent, [&](Node node) { return isAtom(node, name); });
}
Node extensionChild(Node parent, const Namespace& space, const char* name) {
    return findChild(parent, [&](Node node) { return isIn(node, space, name); });
}

// ---- Shared field helpers ---------------------------------------------------------------------

struct Context {
    const HttpMeta& meta;
    const xml::Document& document;
    EntityBudget budget;
    int clampedDates = 0;
};

QString textOf(Node node, Context& context) {
    return node == nullptr ? QString() : xml::text(node, context.budget);
}

// RSS markup is normally escaped, but some generators nest it as real elements.
QString markupOf(Node node, const QUrl& base, Context& context) {
    if (node == nullptr) return QString();
    return xml::hasElementChild(node) ? xml::innerHtml(node, base, context.budget)
                                      : xml::text(node, context.budget);
}

QUrl urlOf(Node node, const QUrl& base, Context& context) {
    if (node == nullptr) return QUrl();
    return xml::resolveWebUrl(xml::text(node, context.budget),
                              xml::scopedBase(node, base, context.budget));
}

std::optional<int> positiveInt(const QString& text) {
    bool ok = false;
    const int value = text.trimmed().toInt(&ok);
    return ok && value > 0 ? std::optional<int>(value) : std::nullopt;
}

std::optional<int> updateIntervalMinutes(Node channel, Context& context) {
    if (const auto ttl = positiveInt(textOf(rssChild(channel, "ttl"), context))) return ttl;

    const QString period =
        textOf(extensionChild(channel, kSyndication, "updatePeriod"), context).trimmed().toLower();
    int minutes = 0;
    if (period == QLatin1String("hourly")) minutes = 60;
    if (period == QLatin1String("daily")) minutes = 24 * 60;
    if (period == QLatin1String("weekly")) minutes = 7 * 24 * 60;
    if (period == QLatin1String("monthly")) minutes = 30 * 24 * 60;
    if (period == QLatin1String("yearly")) minutes = 365 * 24 * 60;
    if (minutes == 0) return std::nullopt;
    const int frequency =
        positiveInt(textOf(extensionChild(channel, kSyndication, "updateFrequency"), context))
            .value_or(1);
    return std::max(1, minutes / frequency);
}

class EnclosureList {
public:
    void add(const QUrl& url, const QString& mime, const QString& length, const QString& title) {
        if (url.isEmpty() || seen_.contains(url)) return;
        seen_.insert(url);
        ParsedEnclosure enclosure;
        enclosure.url = url;
        enclosure.mime = mime.trimmed();
        bool ok = false;
        const qint64 bytes = length.trimmed().toLongLong(&ok);
        // Generators write length="0" when they do not know the size.
        enclosure.byteLength = ok && bytes > 0 ? bytes : -1;
        enclosure.title = collapseWhitespace(title);
        items_.append(enclosure);
    }

    QVector<ParsedEnclosure> take() { return std::move(items_); }

private:
    QVector<ParsedEnclosure> items_;
    QSet<QUrl> seen_;
};

void addMediaElement(Node node, const QUrl& outerBase, Context& context, EnclosureList* list) {
    const QUrl base = xml::scopedBase(node, outerBase, context.budget);
    const bool thumbnail = isIn(node, kMedia, "thumbnail");
    QString mime = xml::attribute(node, "type", context.budget);
    if (mime.isEmpty()) {
        // Without a type only the kind is known; "image/*" keeps that much for the reader.
        const QString medium = xml::attribute(node, "medium", context.budget).trimmed().toLower();
        if (thumbnail || medium == QLatin1String("image")) {
            mime = QStringLiteral("image/*");
        } else if (medium == QLatin1String("audio") || medium == QLatin1String("video")) {
            mime = medium + QLatin1String("/*");
        }
    }
    list->add(xml::resolveWebUrl(xml::attribute(node, "url", context.budget), base), mime,
              xml::attribute(node, "fileSize", context.budget),
              textOf(extensionChild(node, kMedia, "title"), context));
}

// Media RSS allows content and thumbnails in the item, in a group, and thumbnails inside content.
void addMedia(Node item, const QUrl& itemBase, Context& context, EnclosureList* list) {
    struct Container {
        Node node;
        QUrl base;
        int depth;
    };
    std::vector<Container> pending{{item, itemBase, 0}};
    while (!pending.empty()) {
        const Container container = pending.back();
        pending.pop_back();
        for (Node child = container.node->children; child != nullptr; child = child->next) {
            const bool content = isIn(child, kMedia, "content");
            if (content || isIn(child, kMedia, "thumbnail")) {
                addMediaElement(child, container.base, context, list);
            }
            if ((content || isIn(child, kMedia, "group")) && container.depth < 2) {
                pending.push_back({child, xml::scopedBase(child, container.base, context.budget),
                                   container.depth + 1});
            }
        }
    }
}

// Video feeds (YouTube) carry their text only here, beside the player or inside its group. The
// first non-empty description wins; the sanitizer sees the result like any other body.
QString mediaDescription(Node item, Context& context) {
    std::vector<std::pair<Node, int>> pending{{item, 0}};
    for (std::size_t next = 0; next < pending.size(); ++next) {
        const auto [container, depth] = pending[next];
        for (Node child = container->children; child != nullptr; child = child->next) {
            if (isIn(child, kMedia, "description")) {
                const QString value = textOf(child, context);
                if (value.trimmed().isEmpty()) continue;
                const QString type =
                    xml::attribute(child, "type", context.budget).trimmed().toLower();
                return type == QLatin1String("html") ? value : plainTextToHtml(value);
            }
            if (depth < 2 &&
                (isIn(child, kMedia, "group") || isIn(child, kMedia, "content"))) {
                pending.push_back({child, depth + 1});
            }
        }
    }
    return QString();
}

// ---- RSS --------------------------------------------------------------------------------------

std::optional<qint64> rssDate(Node item, Context& context) {
    return firstFeedDate({textOf(rssChild(item, "pubDate"), context),
                          textOf(extensionChild(item, kDublinCore, "date"), context),
                          textOf(extensionChild(item, kAtom, "updated"), context)});
}

QVector<ParsedEnclosure> rssEnclosures(Node item, const QUrl& base, Context& context) {
    EnclosureList list;
    for (Node child = item->children; child != nullptr; child = child->next) {
        const bool rdf = isIn(child, kEnclosure, "enclosure");
        if (!rdf && !isRss(child, "enclosure")) continue;
        QString url = xml::attributeAnyNamespace(child, "url", context.budget);
        if (url.isEmpty()) url = xml::attributeAnyNamespace(child, "resource", context.budget);
        list.add(xml::resolveWebUrl(url, xml::scopedBase(child, base, context.budget)),
                 xml::attributeAnyNamespace(child, "type", context.budget),
                 xml::attributeAnyNamespace(child, "length", context.budget), QString());
    }
    addMedia(item, base, context, &list);
    return list.take();
}

ParsedItem rssItem(Node node, const QUrl& outerBase, bool rdf, Context& context) {
    const QUrl base = xml::scopedBase(node, outerBase, context.budget);
    ParsedItem item;
    item.title = ambiguousTitleToText(textOf(rssChild(node, "title"), context));

    Node link = rssChild(node, "link");
    item.url = urlOf(link, base, context);
    if (rdf) {
        item.guid = xml::attributeAnyNamespace(node, "about", context.budget).trimmed();
        if (item.guid.isEmpty()) item.guid = textOf(link, context).trimmed();
    } else if (Node guid = rssChild(node, "guid")) {
        item.guid = textOf(guid, context).trimmed();
        // Permalink is the default, so only an explicit "false" rules the guid out as a link. It
        // must be absolute: a bare id would resolve against the base into a link to nowhere.
        const QString permalink = xml::attribute(guid, "isPermaLink", context.budget).trimmed();
        if (item.url.isEmpty() &&
            permalink.compare(QLatin1String("false"), Qt::CaseInsensitive) != 0) {
            item.url = xml::resolveWebUrl(item.guid, QUrl());
        }
    }

    item.author = collapseWhitespace(textOf(extensionChild(node, kDublinCore, "creator"), context));
    if (item.author.isEmpty()) {
        item.author = collapseWhitespace(textOf(rssChild(node, "author"), context));
    }

    const QString description = markupOf(rssChild(node, "description"), base, context);
    item.html = markupOf(extensionChild(node, kContent, "encoded"), base, context);
    if (item.html.trimmed().isEmpty()) item.html = description;
    item.summary = htmlToPlainText(description, kMaxSummaryLength);
    if (item.html.trimmed().isEmpty()) {
        item.html = mediaDescription(node, context);
        item.summary = htmlToPlainText(item.html, kMaxSummaryLength);
    }
    item.enclosures = rssEnclosures(node, base, context);
    return item;
}

// ---- Atom -------------------------------------------------------------------------------------

enum class AtomText { Text, Html, Xhtml, Unsupported };

AtomText atomTextType(Node node, Context& context) {
    const QString type = xml::attribute(node, "type", context.budget).trimmed().toLower();
    if (type.isEmpty() || type == QLatin1String("text") || type == QLatin1String("text/plain")) {
        return AtomText::Text;
    }
    if (type == QLatin1String("html") || type == QLatin1String("text/html")) return AtomText::Html;
    if (type == QLatin1String("xhtml") || type == QLatin1String("application/xhtml+xml")) {
        return AtomText::Xhtml;
    }
    return AtomText::Unsupported;
}

QString atomHtml(Node node, const QUrl& outerBase, Context& context) {
    if (node == nullptr) return QString();
    switch (atomTextType(node, context)) {
        case AtomText::Text:
            return plainTextToHtml(textOf(node, context));
        case AtomText::Html:
            return textOf(node, context);
        case AtomText::Xhtml: {
            // The mandatory wrapper <div> is not part of the content.
            Node wrapper =
                findChild(node, [](Node child) { return xml::hasLocalName(child, "div"); });
            if (wrapper == nullptr) return xml::innerHtml(node, outerBase, context.budget);
            return xml::innerHtml(wrapper, xml::scopedBase(node, outerBase, context.budget),
                                  context.budget);
        }
        case AtomText::Unsupported:
            break;
    }
    return QString();
}

QString atomPlainText(Node node, Context& context, qsizetype maxLength = -1) {
    if (node == nullptr) return QString();
    const QString value = textOf(node, context);
    return atomTextType(node, context) == AtomText::Html ? htmlToPlainText(value, maxLength)
                                                         : collapseWhitespace(value, maxLength);
}

QString atomAuthor(Node parent, Context& context) {
    Node author = atomChild(parent, "author");
    if (author == nullptr) return QString();
    return collapseWhitespace(textOf(atomChild(author, "name"), context));
}

QString linkRelation(Node link, Context& context) {
    const QString relation = xml::attribute(link, "rel", context.budget).trimmed().toLower();
    return relation.isEmpty() ? QStringLiteral("alternate") : relation;
}

QUrl linkTarget(Node link, const QUrl& base, Context& context) {
    return xml::resolveWebUrl(xml::attribute(link, "href", context.budget),
                              xml::scopedBase(link, base, context.budget));
}

QUrl atomAlternate(Node parent, const QUrl& base, Context& context) {
    for (Node child = parent->children; child != nullptr; child = child->next) {
        if (!isAtom(child, "link") || linkRelation(child, context) != QLatin1String("alternate")) {
            continue;
        }
        const QUrl url = linkTarget(child, base, context);
        if (!url.isEmpty()) return url;
    }
    return QUrl();
}

std::optional<qint64> atomDate(Node entry, Context& context) {
    // "issued" and "modified" are the Atom 0.3 names.
    return firstFeedDate({textOf(atomChild(entry, "published"), context),
                          textOf(atomChild(entry, "issued"), context),
                          textOf(atomChild(entry, "updated"), context),
                          textOf(atomChild(entry, "modified"), context)});
}

ParsedItem atomItem(Node node, const QUrl& outerBase, const QString& feedAuthor, Context& context) {
    const QUrl base = xml::scopedBase(node, outerBase, context.budget);
    ParsedItem item;
    item.guid = textOf(atomChild(node, "id"), context).trimmed();
    item.url = atomAlternate(node, base, context);
    item.title = atomPlainText(atomChild(node, "title"), context);
    item.author = atomAuthor(node, context);
    if (item.author.isEmpty()) item.author = feedAuthor;

    Node summary = atomChild(node, "summary");
    item.html = atomHtml(atomChild(node, "content"), base, context);
    if (item.html.trimmed().isEmpty()) item.html = atomHtml(summary, base, context);
    item.summary = atomPlainText(summary, context, kMaxSummaryLength);
    if (item.html.trimmed().isEmpty()) {
        item.html = mediaDescription(node, context);
        if (item.summary.isEmpty()) {
            item.summary = htmlToPlainText(item.html, kMaxSummaryLength);
        }
    }

    EnclosureList enclosures;
    for (Node child = node->children; child != nullptr; child = child->next) {
        if (!isAtom(child, "link") || linkRelation(child, context) != QLatin1String("enclosure")) {
            continue;
        }
        enclosures.add(linkTarget(child, base, context),
                       xml::attribute(child, "type", context.budget),
                       xml::attribute(child, "length", context.budget),
                       xml::attribute(child, "title", context.budget));
    }
    addMedia(node, base, context, &enclosures);
    item.enclosures = enclosures.take();
    return item;
}

// ---- Documents --------------------------------------------------------------------------------

struct ItemNode {
    Node node;
    QUrl base;  // In force around the item.
};

template <typename Predicate>
void collectItems(Node parent, const QUrl& base, const Context& context, Predicate&& isItem,
                  QVector<ItemNode>* items) {
    for (Node child = parent->children; child != nullptr; child = child->next) {
        // An item cut off by the end of the input would be stored with missing fields and then
        // never look new again, so it waits for the next fetch.
        if (isItem(child) && xml::hasElementChild(child) && !context.document.isUnfinished(child)) {
            items->append({child, base});
        }
    }
}

template <typename Date, typename Build>
void buildItems(const QVector<ItemNode>& nodes, Context& context, Date&& dateOf, Build&& build,
                ParsedFeed* feed) {
    QVector<std::optional<qint64>> dates;
    dates.reserve(nodes.size());
    for (const ItemNode& item : nodes) dates.append(dateOf(item.node, context));
    for (const qsizetype index : newestItems(dates, context.meta.fetchedAt)) {
        ParsedItem item = build(nodes.at(index));
        if (context.budget.exhausted()) return;
        if (!hasContent(item)) continue;
        if (finishItem(&item, dates.at(index), context.meta.fetchedAt)) ++context.clampedDates;
        feed->items.append(std::move(item));
    }
}

// RSS 0.9x/2.0 nest items in the channel; RSS 0.90 and 1.0 put them beside it.
bool parseRss(Node root, bool rdf, Context& context, ParseResult* result) {
    Node channel = rssChild(root, "channel");
    if (channel == nullptr) {
        result->error = QStringLiteral("RSS feed has no channel");
        return false;
    }
    ParsedFeed& feed = result->feed;
    const QUrl rootBase = xml::scopedBase(root, context.meta.finalUrl, context.budget);
    const QUrl base = xml::scopedBase(channel, rootBase, context.budget);
    feed.title = ambiguousTitleToText(textOf(rssChild(channel, "title"), context));
    feed.siteUrl = urlOf(rssChild(channel, "link"), base, context);
    feed.description = htmlToPlainText(textOf(rssChild(channel, "description"), context));
    feed.ttlMinutes = updateIntervalMinutes(channel, context);
    for (Node parent : {channel, root}) {
        Node image = rssChild(parent, "image");
        if (image == nullptr || !feed.iconUrl.isEmpty()) continue;
        const QUrl imageBase =
            xml::scopedBase(image, parent == channel ? base : rootBase, context.budget);
        feed.iconUrl = urlOf(rssChild(image, "url"), imageBase, context);
    }

    QVector<ItemNode> items;
    const auto isItem = [](Node node) { return isRss(node, "item"); };
    collectItems(channel, base, context, isItem, &items);
    collectItems(root, rootBase, context, isItem, &items);
    buildItems(
        items, context, rssDate,
        [&](const ItemNode& item) { return rssItem(item.node, item.base, rdf, context); }, &feed);
    result->format = rdf ? QStringLiteral("rss1") : QStringLiteral("rss2");
    return true;
}

bool parseAtom(Node root, Context& context, ParseResult* result) {
    ParsedFeed& feed = result->feed;
    const QUrl base = xml::scopedBase(root, context.meta.finalUrl, context.budget);
    feed.title = atomPlainText(atomChild(root, "title"), context);
    feed.siteUrl = atomAlternate(root, base, context);
    Node subtitle = atomChild(root, "subtitle");
    feed.description =
        atomPlainText(subtitle != nullptr ? subtitle : atomChild(root, "tagline"), context);
    feed.iconUrl = urlOf(atomChild(root, "icon"), base, context);
    if (feed.iconUrl.isEmpty()) feed.iconUrl = urlOf(atomChild(root, "logo"), base, context);
    const QString feedAuthor = atomAuthor(root, context);

    QVector<ItemNode> entries;
    collectItems(root, base, context, [](Node node) { return isAtom(node, "entry"); }, &entries);
    buildItems(
        entries, context, atomDate,
        [&](const ItemNode& item) { return atomItem(item.node, item.base, feedAuthor, context); },
        &feed);
    result->format = QStringLiteral("atom1");
    return true;
}

// The charset parameter of a Content-Type value, or empty.
QByteArray charsetOf(const QString& contentType) {
    const QStringList parameters = contentType.split(QLatin1Char(';')).mid(1);
    for (const QString& parameter : parameters) {
        const qsizetype equals = parameter.indexOf(QLatin1Char('='));
        if (equals < 0 || parameter.left(equals).trimmed().compare(QLatin1String("charset"),
                                                                   Qt::CaseInsensitive) != 0) {
            continue;
        }
        QString value = parameter.mid(equals + 1).trimmed();
        value.remove(QLatin1Char('"')).remove(QLatin1Char('\''));
        return value.toLatin1();
    }
    return QByteArray();
}

// The encoding to force on libxml2, or empty to let it read the byte order mark or declaration.
// Servers often send a charset the body contradicts, so one that cannot be right is ignored.
QByteArray encodingHint(const QByteArray& body, bool hadUtf8Mark, const QString& contentType) {
    if (hadUtf8Mark) return QByteArrayLiteral("UTF-8");
    const QByteArray charset = charsetOf(contentType);
    if (charset.isEmpty() || !xml::isKnownEncoding(charset)) return QByteArray();
    const bool wideBody =
        body.size() > 1 && (body.at(0) == '\0' || body.at(1) == '\0' ||
                            body.startsWith("\xFF\xFE") || body.startsWith("\xFE\xFF"));
    const QByteArray lower = charset.toLower();
    const bool wideCharset =
        lower.startsWith("utf-16") || lower.startsWith("utf-32") || lower.contains("ucs");
    if (wideBody != wideCharset || body.startsWith("\xFF\xFE") || body.startsWith("\xFE\xFF")) {
        return QByteArray();
    }
    if ((lower == "utf-8" || lower == "utf8") && !QUtf8StringView(body).isValidUtf8()) {
        return QByteArray();
    }
    return charset;
}

ParseResult parseXmlFeed(const QByteArray& body, bool hadUtf8Mark, const HttpMeta& meta) {
    ParseResult result;
    const xml::Document document = xml::parse(xml::escapeStrayAmpersands(body),
                                              encodingHint(body, hadUtf8Mark, meta.contentType));
    if (!document.doc) {
        result.error = document.error;
        return result;
    }

    Context context{meta, document, {}, 0};
    Node root = xmlDocGetRootElement(document.doc.get());
    bool parsed = false;
    if (xml::hasLocalName(root, "rss")) {
        parsed = parseRss(root, false, context, &result);
    } else if (xml::hasLocalName(root, "RDF")) {
        parsed = parseRss(root, true, context, &result);
    } else if (isAtom(root, "feed")) {
        parsed = parseAtom(root, context, &result);
    } else {
        result.error = QStringLiteral("Not a recognized feed format");
    }
    if (context.budget.exhausted()) {
        ParseResult rejected;
        rejected.error = QStringLiteral("XML exceeds parser safety limits");
        return rejected;
    }
    if (parsed) logClampedDates(context.clampedDates, meta);
    result.ok = parsed;
    return result;
}

}  // namespace

ParseResult FeedParser::parse(const QByteArray& body, const HttpMeta& meta) {
    ParseResult result;
    if (body.isEmpty()) {
        result.error = QStringLiteral("Empty response body");
        return result;
    }
    if (body.size() > kMaxFeedBytes) {
        result.error = QStringLiteral("Feed exceeds the 10 MB size limit");
        return result;
    }

    const bool hadUtf8Mark = body.startsWith("\xEF\xBB\xBF");
    qsizetype start = hadUtf8Mark ? 3 : 0;
    // Blank lines before the XML declaration are a common fault that would void the declaration.
    while (start < body.size() && QByteArrayView(" \t\r\n").contains(body.at(start))) ++start;
    if (start == body.size()) {
        result.error = QStringLiteral("Empty response body");
        return result;
    }
    const QByteArray content = start == 0 ? body : body.mid(start);

    // A JSON content type is not trusted over a body that is plainly markup.
    const bool json = content.at(0) == '{' ||
                      (content.at(0) != '<' &&
                       meta.contentType.contains(QLatin1String("json"), Qt::CaseInsensitive));
    return json ? parseJsonFeed(content, meta) : parseXmlFeed(content, hadUtf8Mark, meta);
}

}  // namespace tide::core
