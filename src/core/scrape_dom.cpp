#include "core/scrape_dom.h"

#include <QHash>
#include <QSet>
#include <QStringDecoder>

#include <lexbor/css/css.h>
#include <lexbor/html/serialize.h>
#include <lexbor/selectors/selectors.h>

#include "core/html_dom.h"
#include "core/html_url.h"
#include "core/xml_text.h"

namespace tide::core {
namespace {

constexpr qsizetype kMaxSelectorLength = 500;
// :nth-child and ~ look at every sibling for every element, so their cost is the square of this.
constexpr int kMaxSiblings = 20'000;
// Matches can be nested, so without a common limit their markup could add up to gigabytes.
constexpr qsizetype kMaxMarkupBytes = 20 * 1024 * 1024;

lxb_dom_node_t* toNode(void* node) { return static_cast<lxb_dom_node_t*>(node); }

QString decode(const QByteArray& page, const QString& contentType) {
    const qsizetype at = contentType.indexOf(QLatin1String("charset="), 0, Qt::CaseInsensitive);
    if (at >= 0) {
        QByteArray name = contentType.mid(at + 8).section(QLatin1Char(';'), 0, 0).trimmed().toLatin1();
        name.replace('"', "");
        QStringDecoder decoder(name.constData());
        if (decoder.isValid()) return decoder.decode(page);
    }
    QStringDecoder decoder = QStringDecoder::decoderForHtml(page);
    if (decoder.isValid()) return decoder.decode(page);
    return QString::fromUtf8(page);
}

bool hasTooManySiblings(lxb_dom_node_t* root) {
    for (lxb_dom_node_t* node = root; node != nullptr; node = html::nextNode(node, root)) {
        int count = 0;
        for (lxb_dom_node_t* child = node->first_child; child != nullptr; child = child->next) {
            if (html::isElement(child) && ++count > kMaxSiblings) return true;
        }
    }
    return false;
}

// The CSS parser and every selector compiled with it.
class SelectorCache {
public:
    SelectorCache() : parser_(lxb_css_parser_create()), memory_(lxb_css_memory_create()) {
        ready_ = lxb_css_parser_init(parser_, nullptr) == LXB_STATUS_OK
                 && lxb_css_memory_init(memory_, 128) == LXB_STATUS_OK;
        // Without this every parse allocates its own arena and hands over its ownership.
        if (ready_) lxb_css_parser_memory_set(parser_, memory_);
        if (ready_) ready_ = lxb_css_parser_selectors_init(parser_) == LXB_STATUS_OK;
    }
    ~SelectorCache() {
        lxb_css_parser_selectors_destroy(parser_);
        lxb_css_memory_destroy(memory_, true);
        lxb_css_parser_destroy(parser_, true);
    }
    SelectorCache(const SelectorCache&) = delete;
    SelectorCache& operator=(const SelectorCache&) = delete;

    const lxb_css_selector_list_t* compile(const QString& selector) {
        const QString key = selector.trimmed();
        const auto cached = compiled_.constFind(key);
        if (cached != compiled_.cend()) return *cached;
        lxb_css_selector_list_t* list = nullptr;
        if (ready_ && !key.isEmpty() && key.size() <= kMaxSelectorLength) {
            const QByteArray bytes = key.toUtf8();
            lxb_css_parser_clean(parser_);
            list = lxb_css_selectors_parse(parser_,
                                           reinterpret_cast<const lxb_char_t*>(bytes.constData()),
                                           static_cast<size_t>(bytes.size()));
            if (parser_->status != LXB_STATUS_OK) list = nullptr;
        }
        compiled_.insert(key, list);
        return list;
    }

private:
    lxb_css_parser_t* parser_;
    lxb_css_memory_t* memory_;
    bool ready_ = false;
    QHash<QString, const lxb_css_selector_list_t*> compiled_;
};

struct MatchCollector {
    QVector<void*> nodes;
    int limit = 0;
};

lxb_status_t collectMatch(lxb_dom_node_t* node, lxb_css_selector_specificity_t, void* context) {
    auto* collector = static_cast<MatchCollector*>(context);
    collector->nodes.append(node);
    return collector->nodes.size() >= collector->limit ? LXB_STATUS_STOP : LXB_STATUS_OK;
}

struct MarkupSink {
    QByteArray bytes;
    qsizetype limit = 0;
};

lxb_status_t appendMarkup(const lxb_char_t* data, size_t length, void* context) {
    auto* sink = static_cast<MarkupSink*>(context);
    if (sink->bytes.size() + static_cast<qsizetype>(length) > sink->limit) {
        return LXB_STATUS_ERROR_OVERFLOW;
    }
    sink->bytes.append(reinterpret_cast<const char*>(data), static_cast<qsizetype>(length));
    return LXB_STATUS_OK;
}

bool breaksLine(const lxb_dom_node_t* node) {
    switch (node->local_name) {
        case LXB_TAG_BR:
        case LXB_TAG_P:
        case LXB_TAG_DIV:
        case LXB_TAG_LI:
        case LXB_TAG_TR:
        case LXB_TAG_BLOCKQUOTE:
        case LXB_TAG_PRE:
        case LXB_TAG_H1:
        case LXB_TAG_H2:
        case LXB_TAG_H3:
        case LXB_TAG_H4: return true;
        default: return false;
    }
}

bool isHidden(const lxb_dom_node_t* node) {
    return html::isHtmlTag(node, LXB_TAG_SCRIPT) || html::isHtmlTag(node, LXB_TAG_STYLE)
           || html::isHtmlTag(node, LXB_TAG_TEMPLATE) || html::isHtmlTag(node, LXB_TAG_NOSCRIPT);
}

}  // namespace

struct ScrapeDocument::Private {
    Private(const QString& source, const QUrl& pageUrl)
        : document(source, html::ParseMode::Document), selectors(lxb_selectors_create()) {
        usable = document.root() != nullptr && lxb_selectors_init(selectors) == LXB_STATUS_OK
                 && !hasTooManySiblings(document.root());
        base = document.root() == nullptr ? pageUrl : html::documentBase(document.root(), pageUrl);
    }
    ~Private() { lxb_selectors_destroy(selectors, true); }
    Private(const Private&) = delete;
    Private& operator=(const Private&) = delete;

    html::Document document;
    lxb_selectors_t* selectors;
    SelectorCache cache;
    QUrl base;
    bool usable = false;
    qsizetype markupLeft = kMaxMarkupBytes;
};

QString ScrapeNode::text(qsizetype maxLength) const {
    return collapseWhitespace(multilineText(maxLength * 4), maxLength);
}

QString ScrapeNode::multilineText(qsizetype maxLength) const {
    if (isNull()) return {};
    lxb_dom_node_t* const root = toNode(node_);
    QString text;
    lxb_dom_node_t* node = root;
    while (node != nullptr && text.size() < maxLength) {
        if (html::isText(node)) {
            // A line break in the source is only a space.
            text += html::textOf(node).replace(QLatin1Char('\n'), QLatin1Char(' '));
        } else if (html::isElement(node)) {
            if (isHidden(node)) {
                node = html::nextNodeSkippingChildren(node, root);
                continue;
            }
            const bool lineStart = text.isEmpty() || text.endsWith(QLatin1Char('\n'));
            if (breaksLine(node) && (!lineStart || node->local_name == LXB_TAG_BR)) {
                text += QLatin1Char('\n');
            }
        }
        node = html::nextNode(node, root);
    }
    return text.left(maxLength).trimmed();
}

QString ScrapeNode::innerHtml() const {
    if (isNull()) return {};
    MarkupSink sink;
    sink.limit = document_->d_->markupLeft;
    for (lxb_dom_node_t* child = toNode(node_)->first_child; child != nullptr;
         child = child->next) {
        if (lxb_html_serialize_tree_cb(child, appendMarkup, &sink) != LXB_STATUS_OK) break;
    }
    document_->d_->markupLeft -= sink.bytes.size();
    return QString::fromUtf8(sink.bytes);
}

QString ScrapeNode::attribute(const char* name) const {
    return isNull() ? QString() : html::attribute(toNode(node_), name);
}

bool ScrapeNode::hasClass(const char* name) const {
    return attribute("class")
        .split(QLatin1Char(' '), Qt::SkipEmptyParts)
        .contains(QLatin1String(name));
}

ScrapeNode ScrapeNode::enclosingLink() const {
    for (lxb_dom_node_t* node = toNode(node_); node != nullptr; node = node->parent) {
        if (html::isHtmlTag(node, LXB_TAG_A) && html::hasAttribute(node, "href")) {
            return {node, document_};
        }
    }
    return {};
}

ScrapeDocument::ScrapeDocument(const QByteArray& page, const QString& contentType,
                               const QUrl& pageUrl)
    : d_(std::make_unique<Private>(decode(page, contentType), pageUrl)) {}

ScrapeDocument::~ScrapeDocument() = default;

bool ScrapeDocument::isUsable() const { return d_->usable; }

QVector<ScrapeNode> ScrapeDocument::all(const QString& selector, ScrapeNode scope,
                                        int limit) const {
    const lxb_css_selector_list_t* list = d_->usable ? d_->cache.compile(selector) : nullptr;
    if (list == nullptr || limit <= 0) return {};
    MatchCollector collector;
    collector.limit = limit;
    lxb_dom_node_t* root = scope.isNull() ? d_->document.root() : toNode(scope.node_);
    const int options = scope.isNull() ? LXB_SELECTORS_OPT_MATCH_FIRST
                                       : LXB_SELECTORS_OPT_MATCH_FIRST | LXB_SELECTORS_OPT_MATCH_ROOT;
    lxb_selectors_opt_set(d_->selectors, static_cast<lxb_selectors_opt_t>(options));
    lxb_selectors_find(d_->selectors, root, list, collectMatch, &collector);
    QVector<ScrapeNode> nodes;
    QSet<void*> seen;
    for (void* node : std::as_const(collector.nodes)) {
        if (seen.contains(node)) continue;
        seen.insert(node);
        nodes.append(ScrapeNode(node, this));
    }
    return nodes;
}

ScrapeNode ScrapeDocument::first(const QString& selector, ScrapeNode scope) const {
    return all(selector, scope, 1).value(0);
}

QUrl ScrapeDocument::resolve(const QString& reference) const {
    return html::resolveWebUrl(reference, d_->base);
}

QString ScrapeDocument::title() const {
    return first(QStringLiteral("title")).text(500);
}

bool ScrapeDocument::isValidSelector(const QString& selector) {
    SelectorCache cache;
    return cache.compile(selector) != nullptr;
}

}  // namespace tide::core
