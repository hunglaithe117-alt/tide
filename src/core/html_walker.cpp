#include "core/html_walker.h"

#include <array>

#include "core/html_url.h"

namespace tide::core::html {
namespace {

constexpr int kMaxImageDimension = 4096;
constexpr int kMaxCellSpan = 1000;
constexpr qsizetype kMaxAttributeLength = 4096;  // For alt, title, type and media.

enum class Action : quint8 {
    Unwrap = 0,  // Keep the children only. The default for everything not listed.
    Allow,
    Block,  // An unlisted block container. Written as <div> so neighbouring text stays apart.
    Drop    // Remove with the whole subtree.
};

using ActionTable = std::array<Action, LXB_TAG__LAST_ENTRY>;

constexpr lxb_tag_id_enum_t kAllowed[] = {
    LXB_TAG_P,      LXB_TAG_BR,    LXB_TAG_A,          LXB_TAG_IMG,        LXB_TAG_FIGURE,
    LXB_TAG_STRONG, LXB_TAG_EM,    LXB_TAG_FIGCAPTION, LXB_TAG_B,          LXB_TAG_I,
    LXB_TAG_U,      LXB_TAG_S,     LXB_TAG_DEL,        LXB_TAG_INS,        LXB_TAG_MARK,
    LXB_TAG_PRE,    LXB_TAG_CODE,  LXB_TAG_UL,         LXB_TAG_BLOCKQUOTE, LXB_TAG_OL,
    LXB_TAG_LI,     LXB_TAG_DL,    LXB_TAG_DT,         LXB_TAG_DD,         LXB_TAG_H1,
    LXB_TAG_H2,     LXB_TAG_H3,    LXB_TAG_H4,         LXB_TAG_H5,         LXB_TAG_H6,
    LXB_TAG_TABLE,  LXB_TAG_THEAD, LXB_TAG_TBODY,      LXB_TAG_TFOOT,      LXB_TAG_TR,
    LXB_TAG_TD,     LXB_TAG_TH,    LXB_TAG_HR,         LXB_TAG_SPAN,       LXB_TAG_DIV,
    LXB_TAG_SUB,    LXB_TAG_SUP,   LXB_TAG_VIDEO,      LXB_TAG_AUDIO,      LXB_TAG_SOURCE,
    LXB_TAG_PICTURE};

// <title>, <noembed> and <noframes> are not article content either: a page title belongs to
// <head>, and the two fallbacks parse as raw markup text that no browser shows.
constexpr lxb_tag_id_enum_t kDropped[] = {
    LXB_TAG_SCRIPT,   LXB_TAG_STYLE,  LXB_TAG_IFRAME,  LXB_TAG_FRAME,    LXB_TAG_FRAMESET,
    LXB_TAG_OBJECT,   LXB_TAG_EMBED,  LXB_TAG_APPLET,  LXB_TAG_FORM,     LXB_TAG_INPUT,
    LXB_TAG_BUTTON,   LXB_TAG_SELECT, LXB_TAG_MATH,    LXB_TAG_TEXTAREA, LXB_TAG_NOSCRIPT,
    LXB_TAG_TEMPLATE, LXB_TAG_SVG,    LXB_TAG_META,    LXB_TAG_LINK,     LXB_TAG_BASE,
    LXB_TAG_HEAD,     LXB_TAG_TITLE,  LXB_TAG_NOEMBED, LXB_TAG_NOFRAMES};

constexpr lxb_tag_id_enum_t kBlocks[] = {
    LXB_TAG_SECTION, LXB_TAG_ARTICLE, LXB_TAG_MAIN,    LXB_TAG_HEADER,  LXB_TAG_FOOTER,
    LXB_TAG_NAV,     LXB_TAG_ASIDE,   LXB_TAG_ADDRESS, LXB_TAG_CENTER,  LXB_TAG_DETAILS,
    LXB_TAG_SUMMARY, LXB_TAG_HGROUP,  LXB_TAG_CAPTION, LXB_TAG_FIELDSET};

ActionTable buildActionTable() {
    ActionTable table{};
    for (const lxb_tag_id_enum_t tag : kAllowed) {
        table[tag] = Action::Allow;
    }
    for (const lxb_tag_id_enum_t tag : kBlocks) {
        table[tag] = Action::Block;
    }
    for (const lxb_tag_id_enum_t tag : kDropped) {
        table[tag] = Action::Drop;
    }
    return table;
}

Action actionFor(const lxb_dom_node_t* element) {
    static const ActionTable kTable = buildActionTable();
    // SVG and MathML subtrees are dropped at their root, so any other foreign element that still
    // turns up here is not trusted either.
    if (element->ns != LXB_NS_HTML) {
        return Action::Drop;
    }
    // Unknown tag names get ids beyond the static table.
    return element->local_name < kTable.size() ? kTable[element->local_name] : Action::Unwrap;
}

// Whole numbers only, with an optional "px". Percentages and anything out of range give 0.
int parseDimension(const QString& raw) {
    QString value = raw.trimmed();
    if (value.endsWith(QLatin1String("px"), Qt::CaseInsensitive)) {
        value.chop(2);
    }
    bool ok = false;
    const int number = value.trimmed().toInt(&ok);
    return ok && number > 0 && number <= kMaxImageDimension ? number : 0;
}

QString shortText(lxb_dom_node_t* element, const char* name) {
    QString value = normalizedText(attribute(element, name));
    if (value.size() > kMaxAttributeLength) {
        const bool splitsPair = value.at(kMaxAttributeLength - 1).isHighSurrogate();
        value.truncate(splitsPair ? kMaxAttributeLength - 1 : kMaxAttributeLength);
    }
    return value;
}

void appendIfPresent(QString* out, lxb_dom_node_t* element, const char* name) {
    const QString value = shortText(element, name);
    if (!value.isEmpty()) {
        *out += attributeText(QLatin1String(name), value);
    }
}

void appendSpan(QString* out, lxb_dom_node_t* cell, const char* name) {
    bool ok = false;
    const int span = attribute(cell, name).trimmed().toInt(&ok);
    if (ok && span > 0 && span <= kMaxCellSpan) {
        *out += attributeText(QLatin1String(name), QString::number(span));
    }
}

// <caption> is not allowlisted and a table cannot hold loose text, so captions move in front of
// their table. Returns the first moved caption, or null.
lxb_dom_node_t* hoistCaptions(lxb_dom_node_t* table) {
    lxb_dom_node_t* first = nullptr;
    lxb_dom_node_t* child = table->first_child;
    while (child != nullptr) {
        lxb_dom_node_t* next = child->next;
        if (isHtmlTag(child, LXB_TAG_CAPTION)) {
            lxb_dom_node_remove_wo_events(child);
            lxb_dom_node_insert_before_wo_events(table, child);
            if (first == nullptr) {
                first = child;
            }
        }
        child = next;
    }
    return first;
}

}  // namespace

ImageAttributes readImage(lxb_dom_node_t* image, const QUrl& base) {
    ImageAttributes result;
    result.source = resolveWebUrl(attribute(image, "src"), base);
    result.alt = shortText(image, "alt");
    result.title = shortText(image, "title");
    result.width = parseDimension(attribute(image, "width"));
    result.height = parseDimension(attribute(image, "height"));
    result.trackingPixel = result.width == 1 && result.height == 1;
    return result;
}

bool AllowlistWalker::replace(lxb_dom_node_t* /*element*/) {
    return false;
}

void AllowlistWalker::recordImage(const QUrl& url) {
    if (!url.isEmpty() && !seenImages_.contains(url)) {
        seenImages_.insert(url);
        imageUrls_.append(url);
    }
}

std::optional<QString> AllowlistWalker::imageAttributes(lxb_dom_node_t* image) {
    const ImageAttributes data = readImage(image, base_);
    if (data.trackingPixel) {
        return std::nullopt;
    }
    const QVector<SrcsetCandidate> candidates = parseSrcset(attribute(image, "srcset"), base_);
    if (data.source.isEmpty() && candidates.isEmpty() && data.alt.trimmed().isEmpty()) {
        return std::nullopt;
    }

    QString out;
    if (!data.source.isEmpty()) {
        out += attributeText(QLatin1String("src"), encodedUrl(data.source));
        recordImage(data.source);
    }
    if (!candidates.isEmpty()) {
        out += attributeText(QLatin1String("srcset"), formatSrcset(candidates));
        if (data.source.isEmpty()) {
            recordImage(candidates.at(*bestCandidate(candidates)).url);
        }
    }
    appendIfPresent(&out, image, "alt");
    appendIfPresent(&out, image, "title");
    if (data.width > 0) {
        out += attributeText(QLatin1String("width"), QString::number(data.width));
    }
    if (data.height > 0) {
        out += attributeText(QLatin1String("height"), QString::number(data.height));
    }
    return out;
}

std::optional<QString> AllowlistWalker::sourceAttributes(lxb_dom_node_t* source) const {
    const lxb_tag_id_t parent = writer_.current();
    if (parent != LXB_TAG_PICTURE && parent != LXB_TAG_VIDEO && parent != LXB_TAG_AUDIO) {
        return std::nullopt;
    }
    const QUrl url = resolveWebUrl(attribute(source, "src"), base_);
    const QVector<SrcsetCandidate> candidates = parseSrcset(attribute(source, "srcset"), base_);
    if (url.isEmpty() && candidates.isEmpty()) {
        return std::nullopt;
    }
    QString out;
    if (!url.isEmpty()) {
        out += attributeText(QLatin1String("src"), encodedUrl(url));
    }
    if (!candidates.isEmpty()) {
        out += attributeText(QLatin1String("srcset"), formatSrcset(candidates));
    }
    appendIfPresent(&out, source, "type");
    appendIfPresent(&out, source, "media");
    return out;
}

QString AllowlistWalker::mediaAttributes(lxb_dom_node_t* media) {
    QString out;
    const QUrl source = resolveWebUrl(attribute(media, "src"), base_);
    if (!source.isEmpty()) {
        out += attributeText(QLatin1String("src"), encodedUrl(source));
    }
    const QUrl poster = resolveWebUrl(attribute(media, "poster"), base_);
    if (!poster.isEmpty()) {
        out += attributeText(QLatin1String("poster"), encodedUrl(poster));
        recordImage(poster);
    }
    appendIfPresent(&out, media, "title");
    return out;
}

std::optional<QString> AllowlistWalker::attributesFor(lxb_dom_node_t* element) {
    QString out;
    switch (element->local_name) {
        case LXB_TAG_A: {
            const QUrl link = resolveLinkUrl(attribute(element, "href"), base_);
            if (!link.isEmpty()) {
                out += attributeText(QLatin1String("href"), encodedUrl(link));
            }
            appendIfPresent(&out, element, "title");
            out += attributeText(QLatin1String("rel"), QStringLiteral("noopener noreferrer"));
            return out;
        }
        case LXB_TAG_IMG:
            return imageAttributes(element);
        case LXB_TAG_SOURCE:
            return sourceAttributes(element);
        case LXB_TAG_VIDEO:
        case LXB_TAG_AUDIO:
            return mediaAttributes(element);
        case LXB_TAG_TD:
        case LXB_TAG_TH:
            appendSpan(&out, element, "colspan");
            appendSpan(&out, element, "rowspan");
            return out;
        default:
            return out;
    }
}

bool AllowlistWalker::walk(lxb_dom_node_t* root) {
    // One entry per DOM level being visited: whether that level's element was written.
    QVector<bool> written;
    bool complete = true;
    lxb_dom_node_t* node = root->first_child;
    while (node != nullptr) {
        bool descend = false;
        bool opened = false;
        if (writer_.isFull()) {
            complete = false;
        } else if (isText(node)) {
            writer_.writeText(textOf(node));
        } else if (isElement(node)) {
            const Action action = actionFor(node);
            if (action == Action::Allow && node->local_name == LXB_TAG_TABLE) {
                if (lxb_dom_node_t* caption = hoistCaptions(node)) {
                    node = caption;
                    continue;
                }
            }
            if (action != Action::Drop && !replace(node)) {
                const bool isVoid = lxb_html_tag_is_void(node->local_name);
                descend = !isVoid;
                if (action == Action::Block) {
                    opened = writer_.open(LXB_TAG_DIV, {});
                } else if (action == Action::Allow) {
                    if (const std::optional<QString> attributes = attributesFor(node)) {
                        if (isVoid) {
                            writer_.writeVoid(node->local_name, *attributes);
                        } else {
                            opened = writer_.open(node->local_name, *attributes);
                        }
                    }
                }
            }
        }

        if (descend && node->first_child != nullptr) {
            written.append(opened);
            node = node->first_child;
            continue;
        }
        if (opened) {
            writer_.close();
        }
        while (node->next == nullptr) {
            node = node->parent;
            if (node == root) {
                return complete && !writer_.isFull();
            }
            if (written.takeLast()) {
                writer_.close();
            }
        }
        node = node->next;
    }
    return complete && !writer_.isFull();
}

}  // namespace tide::core::html
