#include "core/xml_util.h"

#include <QByteArrayView>
#include <QLatin1String>
#include <QSet>
#include <QStringView>

#include <libxml/encoding.h>
#include <libxml/entities.h>
#include <libxml/xmlerror.h>

#include <algorithm>
#include <mutex>

#include "core/xml_text.h"

namespace tide::core::xml {
namespace {

// Options deliberately left out, because each one reopens an attack:
//   XML_PARSE_NOENT     substitutes entities, which enables XXE and expansion bombs
//   XML_PARSE_DTDLOAD   fetches external DTDs
//   XML_PARSE_DTDVALID  implies loading the DTD
//   XML_PARSE_HUGE      removes libxml2's depth and size limits
constexpr int kParseOptions = XML_PARSE_NONET | XML_PARSE_COMPACT | XML_PARSE_RECOVER |
                              XML_PARSE_NOERROR | XML_PARSE_NOWARNING;

constexpr int kMaxEntityDepth = 16;
// Charged for every reference, so entities that expand to nothing still use up the budget.
constexpr qint64 kEntityReferenceCost = 20;

xmlParserInput* refuseExternalEntity(const char* /*url*/, const char* /*id*/,
                                     xmlParserCtxt* /*context*/) {
    return nullptr;
}

void initialiseOnce() {
    static std::once_flag flag;
    std::call_once(flag, [] {
        xmlInitParser();
        xmlSetExternalEntityLoader(refuseExternalEntity);
    });
}

const char* chars(const xmlChar* value) noexcept {
    return reinterpret_cast<const char*>(value);
}

QString toQString(const xmlChar* value) {
    return value == nullptr ? QString() : QString::fromUtf8(chars(value));
}

struct SaxState {
    xmlSAXHandler defaults{};
    std::vector<const xmlNode*> open;
};

SaxState& stateOf(void* context) {
    return *static_cast<SaxState*>(xmlCtxtGetPrivate(static_cast<xmlParserCtxt*>(context)));
}

// After any well-formedness error libxml2 silently drops every later "&lt;" and "&amp;" in
// element content, even in recovery mode: one stray "&nbsp;" would strip the markup from the rest
// of the feed. Clearing the flag keeps those references; the limit checks do not depend on it.
void keepReferencesAfterError(void* context) {
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
    static_cast<xmlParserCtxt*>(context)->wellFormed = 1;
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
}

void onStartElement(void* context, const xmlChar* name, const xmlChar* prefix, const xmlChar* uri,
                    int namespaceCount, const xmlChar** namespaces, int attributeCount,
                    int defaultedCount, const xmlChar** attributes) {
    SaxState& state = stateOf(context);
    state.defaults.startElementNs(context, name, prefix, uri, namespaceCount, namespaces,
                                  attributeCount, defaultedCount, attributes);
    state.open.push_back(xmlCtxtGetNode(static_cast<xmlParserCtxt*>(context)));
    keepReferencesAfterError(context);
}

void onEndElement(void* context, const xmlChar* name, const xmlChar* prefix, const xmlChar* uri) {
    SaxState& state = stateOf(context);
    const xmlNode* closing = xmlCtxtGetNode(static_cast<xmlParserCtxt*>(context));
    const auto found = std::find(state.open.rbegin(), state.open.rend(), closing);
    if (found != state.open.rend()) {
        state.open.erase(std::next(found).base(), state.open.end());
    }
    state.defaults.endElementNs(context, name, prefix, uri);
    keepReferencesAfterError(context);
}

void onCharacters(void* context, const xmlChar* value, int length) {
    stateOf(context).defaults.characters(context, value, length);
    keepReferencesAfterError(context);
}

void onReference(void* context, const xmlChar* name) {
    stateOf(context).defaults.reference(context, name);
    keepReferencesAfterError(context);
}

void installSaxHooks(xmlParserCtxt* context, SaxState* state) {
    xmlSAXHandler* sax = xmlCtxtGetSaxHandler(context);
    state->defaults = *sax;
    xmlCtxtSetPrivate(context, state);
    sax->startElementNs = onStartElement;
    sax->endElementNs = onEndElement;
    sax->characters = onCharacters;
    // libxml2 treats the two callbacks being equal as "blank text is content".
    sax->ignorableWhitespace = onCharacters;
    sax->reference = onReference;
}

bool declaresExternalEntity(const xmlDtd* dtd) {
    if (dtd == nullptr) return false;
    for (const xmlNode* node = dtd->children; node != nullptr; node = node->next) {
        if (node->type != XML_ENTITY_DECL) continue;
        switch (reinterpret_cast<const xmlEntity*>(node)->etype) {
            case XML_EXTERNAL_GENERAL_PARSED_ENTITY:
            case XML_EXTERNAL_GENERAL_UNPARSED_ENTITY:
            case XML_EXTERNAL_PARAMETER_ENTITY:
                return true;
            default:
                break;
        }
    }
    return false;
}

bool trippedLimit(const xmlParserCtxt* context) {
    const xmlError* error = xmlCtxtGetLastError(const_cast<xmlParserCtxt*>(context));
    return error != nullptr &&
           (error->code == XML_ERR_RESOURCE_LIMIT || error->code == XML_ERR_ENTITY_LOOP);
}

void appendEntity(const xmlDoc* doc, const QString& name, int depth, EntityBudget& budget,
                  QString* out);

// Entity values keep their nested references unexpanded, so they are resolved here.
void appendEntityValue(const xmlDoc* doc, const QString& value, int depth, EntityBudget& budget,
                       QString* out) {
    qsizetype position = 0;
    while (position < value.size() && !budget.exhausted()) {
        const qsizetype ampersand = value.indexOf(QLatin1Char('&'), position);
        const qsizetype semicolon = ampersand < 0 ? -1 : value.indexOf(QLatin1Char(';'), ampersand);
        const qsizetype literalEnd = semicolon < 0 ? value.size() : ampersand;
        out->append(QStringView(value).mid(position, literalEnd - position));
        budget.remaining -= literalEnd - position;
        if (semicolon < 0) return;
        appendEntity(doc, value.mid(ampersand + 1, semicolon - ampersand - 1), depth + 1, budget,
                     out);
        position = semicolon + 1;
    }
}

void appendEntity(const xmlDoc* doc, const QString& name, int depth, EntityBudget& budget,
                  QString* out) {
    if (budget.exhausted()) return;
    if (name.startsWith(QLatin1Char('#'))) {
        out->append(decodeEntityName(name));
        budget.remaining -= 1;
        return;
    }
    const xmlEntity* entity =
        xmlGetDocEntity(doc, reinterpret_cast<const xmlChar*>(name.toUtf8().constData()));
    if (entity == nullptr) {
        // Undeclared: almost always an HTML name such as "nbsp" that the author forgot to escape.
        const QString decoded = decodeEntityName(name);
        out->append(decoded.isEmpty() ? QLatin1Char('&') + name + QLatin1Char(';') : decoded);
        return;
    }
    if (entity->etype == XML_INTERNAL_PREDEFINED_ENTITY) {
        out->append(toQString(entity->content));
        return;
    }
    if (entity->etype != XML_INTERNAL_GENERAL_ENTITY) return;
    budget.remaining -= kEntityReferenceCost;
    if (depth >= kMaxEntityDepth) {
        budget.remaining = -1;
        return;
    }
    appendEntityValue(doc, toQString(entity->content), depth, budget, out);
}

// Text of a single node, not of its children.
void appendOwnText(const xmlNode* node, EntityBudget& budget, QString* out) {
    if (node->type == XML_TEXT_NODE || node->type == XML_CDATA_SECTION_NODE) {
        out->append(toQString(node->content));
    } else if (node->type == XML_ENTITY_REF_NODE) {
        appendEntity(node->doc, toQString(node->name), 0, budget, out);
    }
}

// Depth-first successor inside `root`. Iterative because the tree depth is chosen by the feed.
// `onLeave` sees each element after its children.
template <typename OnLeave>
const xmlNode* nextNode(const xmlNode* node, const xmlNode* root, OnLeave&& onLeave) {
    if (node->type == XML_ELEMENT_NODE) {
        if (node->children != nullptr) return node->children;
        if (node == root) return nullptr;
        onLeave(node);
    }
    while (node != root) {
        if (node->next != nullptr) return node->next;
        node = node->parent;
        if (node != root) onLeave(node);
    }
    return nullptr;
}

QString attributeValue(const xmlAttr* attribute, EntityBudget& budget) {
    // Non-null even when empty, so callers can tell "" from absent.
    QString value = QStringLiteral("");
    for (const xmlNode* child = attribute->children; child != nullptr; child = child->next) {
        appendOwnText(child, budget, &value);
    }
    return value;
}

bool isWebUrl(const QUrl& url) {
    return url.isValid() && !url.host().isEmpty() &&
           (url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https"));
}

bool isVoidElement(const QString& name) {
    static const QSet<QString> names{
        QStringLiteral("area"), QStringLiteral("base"),   QStringLiteral("br"),
        QStringLiteral("col"),  QStringLiteral("embed"),  QStringLiteral("hr"),
        QStringLiteral("img"),  QStringLiteral("input"),  QStringLiteral("link"),
        QStringLiteral("meta"), QStringLiteral("source"), QStringLiteral("track"),
        QStringLiteral("wbr")};
    return names.contains(name);
}

void appendStartTag(const xmlNode* node, const QUrl& base, EntityBudget& budget, QString* out) {
    out->append(QLatin1Char('<') + toQString(node->name));
    for (const xmlAttr* item = node->properties; item != nullptr; item = item->next) {
        if (item->ns != nullptr) continue;
        const QString name = toQString(item->name);
        QString value = attributeValue(item, budget);
        if (name == QLatin1String("href") || name == QLatin1String("src") ||
            name == QLatin1String("poster")) {
            const QString reference = value.trimmed();
            // A fragment points into the article itself.
            if (!reference.startsWith(QLatin1Char('#')) && QUrl(reference).isRelative()) {
                const QUrl resolved = resolveWebUrl(reference, base);
                if (!resolved.isEmpty()) value = resolved.toString(QUrl::FullyEncoded);
            }
        }
        out->append(QLatin1Char(' ') + name + QLatin1String("=\"") + value.toHtmlEscaped() +
                    QLatin1Char('"'));
    }
    out->append(QLatin1Char('>'));
}

// Length of the reference at `position` ("&amp;", "&#160;"), or 0 when the '&' stands alone.
qsizetype referenceLength(QByteArrayView bytes, qsizetype position) {
    constexpr qsizetype kMaxReference = 64;
    const QByteArrayView window =
        bytes.sliced(position).first(std::min(kMaxReference, bytes.size() - position));
    const qsizetype semicolon = window.indexOf(';');
    if (semicolon < 2) return 0;
    const QByteArrayView name = window.sliced(1, semicolon - 1);
    const auto isDigit = [](char c) { return c >= '0' && c <= '9'; };
    const auto isLetter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    if (name.front() == '#') {
        const bool hex = name.size() > 1 && name.at(1) == 'x';
        const QByteArrayView digits = name.sliced(hex ? 2 : 1);
        const bool valid =
            !digits.isEmpty() && std::all_of(digits.begin(), digits.end(), [&](char c) {
                return isDigit(c) || (hex && ((c | 0x20) >= 'a' && (c | 0x20) <= 'f'));
            });
        return valid ? semicolon + 1 : 0;
    }
    // A non-ASCII byte may be part of a declared entity name.
    const auto isNameByte = [&](char c) {
        return isLetter(c) || isDigit(c) || c == '_' || c == '-' || c == '.' || c == ':' ||
               static_cast<unsigned char>(c) >= 0x80;
    };
    const bool valid = !isDigit(name.front()) && name.front() != '-' && name.front() != '.' &&
                       std::all_of(name.begin(), name.end(), isNameByte);
    return valid ? semicolon + 1 : 0;
}

// Position after the section that starts at `position` when '&' has no meaning in it, otherwise
// `position` itself. A section that never ends reaches the end of the input.
qsizetype skipLiteralSection(QByteArrayView bytes, qsizetype position) {
    const auto endOf = [&](QByteArrayView terminator) {
        const qsizetype found = bytes.indexOf(terminator, position);
        return found < 0 ? bytes.size() : found + terminator.size();
    };
    const QByteArrayView rest = bytes.sliced(position);
    if (rest.startsWith("<![CDATA[")) return endOf("]]>");
    if (rest.startsWith("<!--")) return endOf("-->");
    if (rest.startsWith("<?")) return endOf("?>");
    if (rest.startsWith("<!DOCTYPE")) {
        // Entity values may legitimately hold an '&', so an internal subset is left alone.
        const qsizetype close = bytes.indexOf('>', position);
        if (close < 0) return bytes.size();
        const bool hasSubset = bytes.sliced(position, close - position).contains('[');
        return hasSubset ? endOf("]>") : close + 1;
    }
    return position;
}

}  // namespace

bool Document::isUnfinished(const xmlNode* node) const noexcept {
    // Whatever followed an open element was put inside it, so it has no next sibling.
    return node->next == nullptr &&
           std::find(unfinished.begin(), unfinished.end(), node) != unfinished.end();
}

Document parse(const QByteArray& bytes, const QByteArray& encoding) {
    initialiseOnce();

    Document result;
    // Declared before the context, which points at it.
    SaxState state;
    const ParserCtxtPtr context(xmlNewParserCtxt());
    if (!context) {
        result.error = QStringLiteral("XML parser could not be created");
        return result;
    }
    installSaxHooks(context.get(), &state);

    DocPtr doc(xmlCtxtReadMemory(context.get(), bytes.constData(), static_cast<int>(bytes.size()),
                                 nullptr, encoding.isEmpty() ? nullptr : encoding.constData(),
                                 kParseOptions));
    if (trippedLimit(context.get())) {
        result.error = QStringLiteral("XML exceeds parser safety limits");
        return result;
    }
    if (!doc) {
        result.error = QStringLiteral("Malformed XML");
        return result;
    }
    // Checked on the parsed DTD, never by searching the bytes: articles about XML legitimately
    // contain "<!ENTITY" inside CDATA.
    if (declaresExternalEntity(doc->intSubset) || declaresExternalEntity(doc->extSubset)) {
        result.error = QStringLiteral("External entity declaration rejected");
        return result;
    }
    if (xmlDocGetRootElement(doc.get()) == nullptr) {
        result.error = QStringLiteral("Malformed XML");
        return result;
    }
    result.doc = std::move(doc);
    result.unfinished = std::move(state.open);
    return result;
}

QByteArray escapeStrayAmpersands(const QByteArray& bytes) {
    // UTF-16 has zero bytes, and ISO-2022 switches character sets with ESC.
    if (bytes.startsWith("\xFF\xFE") || bytes.startsWith("\xFE\xFF") || bytes.contains('\0') ||
        bytes.contains('\x1B')) {
        return bytes;
    }
    const QByteArrayView view(bytes);
    QByteArray out;
    qsizetype copied = 0;
    qsizetype position = 0;
    while (position < view.size()) {
        const char current = view.at(position);
        if (current == '<') {
            position = std::max(position + 1, skipLiteralSection(view, position));
        } else if (current == '&') {
            const qsizetype length = referenceLength(view, position);
            if (length == 0) {
                out.append(view.sliced(copied, position + 1 - copied)).append("amp;");
                copied = position + 1;
            }
            position += std::max<qsizetype>(length, 1);
        } else {
            ++position;
        }
    }
    if (copied == 0) return bytes;
    out.append(view.sliced(copied));
    return out;
}

bool isKnownEncoding(const QByteArray& encoding) {
    initialiseOnce();
    xmlCharEncodingHandler* handler = nullptr;
    const xmlParserErrors status = xmlCreateCharEncodingHandler(encoding.constData(), XML_ENC_INPUT,
                                                                nullptr, nullptr, &handler);
    // UTF-8 needs no conversion and reports success with a null handler.
    if (handler != nullptr) xmlCharEncCloseFunc(handler);
    return status == XML_ERR_OK;
}

QString text(const xmlNode* node, EntityBudget& budget) {
    QString out;
    const auto ignoreLeave = [](const xmlNode*) {};
    for (const xmlNode* at = nextNode(node, node, ignoreLeave);
         at != nullptr && !budget.exhausted(); at = nextNode(at, node, ignoreLeave)) {
        appendOwnText(at, budget, &out);
    }
    return out;
}

QString attribute(const xmlNode* node, const char* name, EntityBudget& budget) {
    for (const xmlAttr* item = node->properties; item != nullptr; item = item->next) {
        if (item->ns == nullptr && qstrcmp(chars(item->name), name) == 0) {
            return attributeValue(item, budget);
        }
    }
    return QString();
}

QString attributeAnyNamespace(const xmlNode* node, const char* name, EntityBudget& budget) {
    for (const xmlAttr* item = node->properties; item != nullptr; item = item->next) {
        if (qstrcmp(chars(item->name), name) == 0) return attributeValue(item, budget);
    }
    return QString();
}

QString innerHtml(const xmlNode* node, const QUrl& base, EntityBudget& budget) {
    QString out;
    // One entry per open element, innermost last.
    std::vector<QUrl> bases{scopedBase(node, base, budget)};
    const auto onLeave = [&](const xmlNode* element) {
        bases.pop_back();
        const QString name = toQString(element->name);
        // An explicit end tag: HTML reads "<div/>" as an element that is still open.
        if (!isVoidElement(name)) out.append(QLatin1String("</") + name + QLatin1Char('>'));
    };
    for (const xmlNode* at = nextNode(node, node, onLeave); at != nullptr && !budget.exhausted();
         at = nextNode(at, node, onLeave)) {
        if (at->type == XML_ELEMENT_NODE) {
            bases.push_back(scopedBase(at, bases.back(), budget));
            appendStartTag(at, bases.back(), budget, &out);
        } else {
            QString content;
            appendOwnText(at, budget, &content);
            out.append(content.toHtmlEscaped());
        }
    }
    return out;
}

bool hasElementChild(const xmlNode* node) noexcept {
    for (const xmlNode* child = node->children; child != nullptr; child = child->next) {
        if (child->type == XML_ELEMENT_NODE) return true;
    }
    return false;
}

bool hasLocalName(const xmlNode* node, const char* name) noexcept {
    return node->type == XML_ELEMENT_NODE && qstrcmp(chars(node->name), name) == 0;
}

QUrl scopedBase(const xmlNode* node, const QUrl& outer, EntityBudget& budget) {
    for (const xmlAttr* item = node->properties; item != nullptr; item = item->next) {
        if (item->ns == nullptr || qstrcmp(chars(item->name), "base") != 0 ||
            !xmlStrEqual(item->ns->href, XML_XML_NAMESPACE)) {
            continue;
        }
        const QUrl resolved = resolveWebUrl(attributeValue(item, budget), outer);
        // A base such as "file:///" is ignored rather than inherited by every link below it.
        return resolved.isEmpty() ? outer : resolved;
    }
    return outer;
}

QUrl resolveWebUrl(const QString& reference, const QUrl& base) {
    const QString trimmed = reference.trimmed();
    if (trimmed.isEmpty()) return QUrl();
    const QUrl parsed(trimmed, QUrl::TolerantMode);
    const QUrl resolved = parsed.isRelative() ? base.resolved(parsed) : parsed;
    return isWebUrl(resolved) ? resolved : QUrl();
}

}  // namespace tide::core::xml
