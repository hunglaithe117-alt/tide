#include "core/html_dom.h"

#include <cstring>

#include "core/html_url.h"

namespace tide::core::html {
namespace {

// A few hundred bytes of markup can make the parser clone formatting elements into every later
// paragraph, so both the list length and the total memory are bounded.
constexpr size_t kMaxActiveFormatting = 128;
constexpr size_t kMaxDomBytes = 128 * 1024 * 1024;
constexpr int kMaxAttributes = 64;

// lexbor's name tables have 128 buckets and never grow, so a large input made of unique tag or
// attribute names would cost quadratic time.
constexpr qsizetype kLargeInputLength = 64 * 1024;
constexpr size_t kLargeTableBuckets = 32 * 1024;

// These switch the tokenizer to raw text. Ignoring the start tag would turn their content into
// markup, so they get some headroom above the normal limit.
bool switchesToRawText(lxb_tag_id_t tag) {
    switch (tag) {
        case LXB_TAG_SCRIPT:
        case LXB_TAG_STYLE:
        case LXB_TAG_TITLE:
        case LXB_TAG_TEXTAREA:
        case LXB_TAG_IFRAME:
        case LXB_TAG_NOEMBED:
        case LXB_TAG_NOFRAMES:
        case LXB_TAG_NOSCRIPT:
        case LXB_TAG_XMP:
        case LXB_TAG_PLAINTEXT:
            return true;
        default:
            return false;
    }
}

bool isFormattingTag(lxb_tag_id_t tag) {
    return lxb_html_tag_is_category(tag, LXB_NS_HTML, LXB_HTML_TAG_CATEGORY_FORMATTING);
}

// Adds up an arena's chunks, visiting each chunk once over the whole parse.
class ArenaMeter {
public:
    explicit ArenaMeter(const lexbor_mraw_t* arena) : arena_(arena) {}

    size_t bytes() {
        const lexbor_mem_chunk_t* current = arena_->mem->chunk;
        if (last_ == nullptr) {
            last_ = arena_->mem->chunk_first;
        }
        while (last_ != current && last_->next != nullptr) {
            closed_ += last_->size;
            last_ = last_->next;
        }
        return closed_ + current->size;
    }

private:
    const lexbor_mraw_t* arena_;
    const lexbor_mem_chunk_t* last_ = nullptr;
    size_t closed_ = 0;
};

// Sits between the tokenizer and the tree builder and drops tokens that would exceed a limit.
struct TokenGuard {
    lxb_html_tokenizer_token_f forward;
    void* forwardContext;
    const lxb_html_tree_t* tree;
    ArenaMeter nodes;
    ArenaMeter text;
    bool overBudget = false;
};

void trimAttributes(lxb_html_token_t* token) {
    // Attributes on a repeated <html> or <body> pile up on one element; nothing reads them.
    if (token->tag_id == LXB_TAG_HTML || token->tag_id == LXB_TAG_BODY) {
        token->attr_first = nullptr;
        token->attr_last = nullptr;
        return;
    }
    // Duplicate detection is linear per attribute.
    int count = 0;
    for (lxb_html_token_attr_t* attr = token->attr_first; attr != nullptr; attr = attr->next) {
        if (++count == kMaxAttributes) {
            attr->next = nullptr;
            token->attr_last = attr;
            return;
        }
    }
}

lxb_html_token_t* guardToken(lxb_html_tokenizer_t* tokenizer, lxb_html_token_t* token,
                             void* context) {
    auto* guard = static_cast<TokenGuard*>(context);

    if (guard->nodes.bytes() + guard->text.bytes() > kMaxDomBytes) {
        guard->overBudget = true;
        tokenizer->status = LXB_STATUS_ERROR_OVERFLOW;
        return nullptr;
    }

    const bool startTag =
        token->tag_id >= LXB_TAG_A && (token->type & LXB_HTML_TOKEN_TYPE_CLOSE) == 0;
    if (startTag) {
        trimAttributes(token);
        const size_t open = guard->tree->open_elements->length;
        const bool nests = !lxb_html_tag_is_void(token->tag_id);
        const size_t limit =
            switchesToRawText(token->tag_id) ? 2 * kMaxOpenElements : kMaxOpenElements;
        if (nests && open >= limit) {
            return token;
        }
        if (isFormattingTag(token->tag_id) &&
            guard->tree->active_formatting->length >= kMaxActiveFormatting) {
            return token;
        }
    }
    return guard->forward(tokenizer, token, guard->forwardContext);
}

bool enlargeTable(lexbor_hash_t** table, size_t entrySize) {
    lexbor_hash_t* larger = lexbor_hash_create();
    if (lexbor_hash_init(larger, kLargeTableBuckets, entrySize) != LXB_STATUS_OK) {
        lexbor_hash_destroy(larger, true);
        return false;
    }
    lexbor_hash_destroy(*table, true);
    *table = larger;
    return true;
}

// Only valid before parsing starts, while both tables are still empty.
bool enlargeNameTables(lxb_dom_document_t* dom) {
    return enlargeTable(&dom->tags, sizeof(lxb_tag_data_t)) &&
           enlargeTable(&dom->attrs, sizeof(lxb_dom_attr_data_t));
}

lxb_status_t feed(lxb_html_document_t* document, const QByteArray& bytes) {
    return lxb_html_document_parse_chunk(document,
                                         reinterpret_cast<const lxb_char_t*>(bytes.constData()),
                                         static_cast<size_t>(bytes.size()));
}

}  // namespace

Document::Document(const QString& source, ParseMode mode) {
    document_ = lxb_html_document_create();
    if (document_ == nullptr) {
        return;
    }
    // Makes <noscript> raw text, as in a browser that runs scripts. Parsed as markup, one unclosed
    // tag inside it would swallow the rest of the article.
    lxb_html_document_scripting_set(document_, true);

    lxb_dom_document_t* dom = lxb_dom_interface_document(document_);
    if ((source.size() > kLargeInputLength && !enlargeNameTables(dom)) ||
        lxb_html_document_parse_chunk_begin(document_) != LXB_STATUS_OK) {
        document_ = lxb_html_document_destroy(document_);
        return;
    }

    QByteArray bytes = source.toUtf8();
    if (bytes.size() > kMaxInputBytes) {
        qsizetype cut = kMaxInputBytes;
        while (cut > 0 && (static_cast<unsigned char>(bytes.at(cut)) & 0xC0U) == 0x80U) {
            --cut;
        }
        bytes.truncate(cut);
        truncated_ = true;
    }

    const auto* parser = static_cast<const lxb_html_parser_t*>(dom->parser);
    lxb_html_tokenizer_t* tokenizer = parser->tkz;
    TokenGuard guard{tokenizer->callback_token_done, tokenizer->callback_token_ctx, parser->tree,
                     ArenaMeter(dom->mraw), ArenaMeter(dom->text)};
    lxb_html_tokenizer_callback_token_done_set(tokenizer, guardToken, &guard);

    // Standards mode matters: in quirks mode a table may sit inside a paragraph.
    static const QByteArray kFragmentPrefix = QByteArrayLiteral("<!DOCTYPE html><body>");
    lxb_status_t status = LXB_STATUS_OK;
    if (mode == ParseMode::Fragment) {
        status = feed(document_, kFragmentPrefix);
    }
    if (status == LXB_STATUS_OK && !bytes.isEmpty()) {
        status = feed(document_, bytes);
    }
    if (status == LXB_STATUS_OK) {
        status = lxb_html_document_parse_chunk_end(document_);
    }
    // The tree built so far is well formed even after an early stop.
    truncated_ = truncated_ || guard.overBudget || status != LXB_STATUS_OK;
    lxb_html_tokenizer_callback_token_done_set(tokenizer, guard.forward, guard.forwardContext);
}

Document::~Document() {
    if (document_ != nullptr) {
        lxb_html_document_destroy(document_);
    }
}

lxb_dom_node_t* Document::root() const {
    return document_ == nullptr ? nullptr : lxb_dom_interface_node(document_);
}

lxb_dom_node_t* Document::body() const {
    if (document_ == nullptr) {
        return nullptr;
    }
    lxb_html_body_element_t* body = lxb_html_document_body_element(document_);
    return body == nullptr ? nullptr : lxb_dom_interface_node(body);
}

bool isElement(const lxb_dom_node_t* node) {
    return node->type == LXB_DOM_NODE_TYPE_ELEMENT;
}

bool isText(const lxb_dom_node_t* node) {
    return node->type == LXB_DOM_NODE_TYPE_TEXT;
}

bool isHtmlTag(const lxb_dom_node_t* node, lxb_tag_id_t tag) {
    return isElement(node) && node->ns == LXB_NS_HTML && node->local_name == tag;
}

QString textOf(lxb_dom_node_t* textNode) {
    const lexbor_str_t& data = lxb_dom_interface_character_data(textNode)->data;
    return QString::fromUtf8(reinterpret_cast<const char*>(data.data),
                             static_cast<qsizetype>(data.length));
}

QString attribute(lxb_dom_node_t* element, const char* name) {
    if (!hasAttribute(element, name)) {
        return {};
    }
    size_t length = 0;
    const lxb_char_t* value = lxb_dom_element_get_attribute(
        lxb_dom_interface_element(element), reinterpret_cast<const lxb_char_t*>(name),
        std::strlen(name), &length);
    return value == nullptr ? QStringLiteral("")
                            : QString::fromUtf8(reinterpret_cast<const char*>(value),
                                                static_cast<qsizetype>(length));
}

bool hasAttribute(lxb_dom_node_t* element, const char* name) {
    return lxb_dom_element_has_attribute(lxb_dom_interface_element(element),
                                         reinterpret_cast<const lxb_char_t*>(name),
                                         std::strlen(name));
}

QUrl documentBase(lxb_dom_node_t* root, const QUrl& pageUrl) {
    for (lxb_dom_node_t* node = root; node != nullptr; node = nextNode(node, root)) {
        if (isHtmlTag(node, LXB_TAG_BASE) && hasAttribute(node, "href")) {
            const QUrl base = resolveWebUrl(attribute(node, "href"), pageUrl);
            return base.isEmpty() ? pageUrl : base;
        }
    }
    return pageUrl;
}

lxb_dom_node_t* nextNodeSkippingChildren(lxb_dom_node_t* node, const lxb_dom_node_t* root) {
    while (node != root) {
        if (node->next != nullptr) {
            return node->next;
        }
        node = node->parent;
    }
    return nullptr;
}

lxb_dom_node_t* nextNode(lxb_dom_node_t* node, const lxb_dom_node_t* root) {
    return node->first_child != nullptr ? node->first_child : nextNodeSkippingChildren(node, root);
}

}  // namespace tide::core::html
