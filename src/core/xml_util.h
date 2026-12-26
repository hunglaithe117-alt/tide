// RAII ownership of libxml2 objects, the one hardened way to parse untrusted XML, and node
// accessors that return Qt types.
//
// Private to tide_core: it names libxml2 types, which no other layer links.
#pragma once

#include <QByteArray>
#include <QString>
#include <QUrl>

#include <libxml/parser.h>
#include <libxml/tree.h>

#include <memory>
#include <vector>

namespace tide::core::xml {

struct DocDeleter {
    void operator()(xmlDoc* doc) const noexcept { xmlFreeDoc(doc); }
};
struct ParserCtxtDeleter {
    void operator()(xmlParserCtxt* context) const noexcept { xmlFreeParserCtxt(context); }
};
using DocPtr = std::unique_ptr<xmlDoc, DocDeleter>;
using ParserCtxtPtr = std::unique_ptr<xmlParserCtxt, ParserCtxtDeleter>;

// `doc` is null exactly when `error` is set. `error` never quotes the document.
struct Document {
    DocPtr doc;
    QString error;
    // Elements the input ended inside of. Recovery keeps them in the tree, half filled.
    std::vector<const xmlNode*> unfinished;

    bool isUnfinished(const xmlNode* node) const noexcept;
};

// Parses in recovery mode with no network, no DTD loading, no entity substitution and libxml2's
// own size limits. Rejects documents that declare an external entity or trip an expansion limit.
// `encoding` overrides the XML declaration; empty means autodetect.
Document parse(const QByteArray& bytes, const QByteArray& encoding);

// Escapes every '&' that does not start a reference, outside CDATA, comments and declarations.
// Recovery would otherwise swallow it with the word that follows: "?a=1&b=2" becomes "?a=1=2".
// Expects an encoding in which ASCII bytes mean ASCII; other input is returned unchanged.
QByteArray escapeStrayAmpersands(const QByteArray& bytes);

// True when libxml2 can decode `encoding`.
bool isKnownEncoding(const QByteArray& encoding);

// How much text a document may produce through entities it declares itself. Entities stay as
// references in the tree, so expansion happens in the accessors below, and libxml2's own limit
// only covers its parse. Shared by all reads of one document.
struct EntityBudget {
    qint64 remaining = 1'000'000;
    bool exhausted() const noexcept { return remaining < 0; }
};

// All text below `node`, with entity references expanded.
QString text(const xmlNode* node, EntityBudget& budget);

// Value of the attribute without a namespace, or a null string when absent.
QString attribute(const xmlNode* node, const char* name, EntityBudget& budget);
// Same, for an attribute in any namespace.
QString attributeAnyNamespace(const xmlNode* node, const char* name, EntityBudget& budget);

// The children of `node` as HTML. Relative link targets are made absolute here because the
// xml:base scopes do not survive serialisation.
QString innerHtml(const xmlNode* node, const QUrl& base, EntityBudget& budget);

bool hasElementChild(const xmlNode* node) noexcept;
bool hasLocalName(const xmlNode* node, const char* name) noexcept;

// The base URL in force inside `node`, given the one in force around it.
QUrl scopedBase(const xmlNode* node, const QUrl& outer, EntityBudget& budget);

// Absolute http(s) URL with a host, or an empty URL.
QUrl resolveWebUrl(const QString& reference, const QUrl& base);

}  // namespace tide::core::xml
