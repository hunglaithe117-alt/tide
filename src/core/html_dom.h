// Bounded lexbor parsing, shared by every HTML consumer in core.
//
// Internal to tide_core: lexbor is a private dependency, so no other layer may include this file.
#pragma once

#include <QByteArray>
#include <QString>
#include <QUrl>

#include <lexbor/dom/dom.h>
#include <lexbor/html/html.h>

namespace tide::core::html {

// Input beyond this is cut off. Downloads are capped far lower; the room is for sanitized output,
// which can be larger than its source and must still parse in full.
inline constexpr qsizetype kMaxInputBytes = 48 * 1024 * 1024;

// The parser keeps no more elements open than this. Scope checks walk the open-element stack, so
// without a bound a page of nested tags costs quadratic time.
inline constexpr size_t kMaxOpenElements = 256;

// What precedes the parsed bytes.
enum class ParseMode {
    Document,  // A whole page: <head> stays apart from <body>.
    Fragment   // An article body: parsed as if already inside <body>, always in standards mode.
};

// Owns one parsed document. Hostile nesting is flattened rather than rejected: past the limits a
// start tag is ignored and its content stays.
class Document {
public:
    Document(const QString& source, ParseMode mode);
    ~Document();

    Document(const Document&) = delete;
    Document& operator=(const Document&) = delete;

    // Null only when lexbor could not allocate.
    lxb_dom_node_t* root() const;
    lxb_dom_node_t* body() const;

    // True when the input or the memory budget ran out and the tail of the input is missing.
    bool truncated() const noexcept { return truncated_; }

private:
    lxb_html_document_t* document_ = nullptr;
    bool truncated_ = false;
};

bool isElement(const lxb_dom_node_t* node);
bool isText(const lxb_dom_node_t* node);
bool isHtmlTag(const lxb_dom_node_t* node, lxb_tag_id_t tag);

QString textOf(lxb_dom_node_t* textNode);

// The attribute's value, or a null string when absent. `name` must be lowercase ASCII.
QString attribute(lxb_dom_node_t* element, const char* name);
bool hasAttribute(lxb_dom_node_t* element, const char* name);

// What relative URLs in the document resolve against: the first <base href>, or `pageUrl` when
// there is none or it is not http/https.
QUrl documentBase(lxb_dom_node_t* root, const QUrl& pageUrl);

// Next node of `root`'s subtree in document order, or null at the end. Iterative, so nesting depth
// never reaches the call stack.
lxb_dom_node_t* nextNode(lxb_dom_node_t* node, const lxb_dom_node_t* root);
// The same, without entering `node`'s children.
lxb_dom_node_t* nextNodeSkippingChildren(lxb_dom_node_t* node, const lxb_dom_node_t* root);

}  // namespace tide::core::html
