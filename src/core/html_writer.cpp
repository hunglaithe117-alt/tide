#include "core/html_writer.h"

#include <QChar>

#include <lexbor/html/tag.h>
#include <lexbor/ns/ns.h>

#include <algorithm>

namespace tide::core::html {
namespace {

bool isTableSection(lxb_tag_id_t tag) {
    return tag == LXB_TAG_THEAD || tag == LXB_TAG_TBODY || tag == LXB_TAG_TFOOT;
}

bool isCell(lxb_tag_id_t tag) {
    return tag == LXB_TAG_TD || tag == LXB_TAG_TH;
}

// Positions where a parser accepts only table structure, never text.
bool isTableStructure(lxb_tag_id_t tag) {
    return tag == LXB_TAG_TABLE || tag == LXB_TAG_TR || isTableSection(tag);
}

bool isHeading(lxb_tag_id_t tag) {
    switch (tag) {
        case LXB_TAG_H1:
        case LXB_TAG_H2:
        case LXB_TAG_H3:
        case LXB_TAG_H4:
        case LXB_TAG_H5:
        case LXB_TAG_H6:
            return true;
        default:
            return false;
    }
}

// A start tag from this set ends an open paragraph.
bool closesParagraph(lxb_tag_id_t tag) {
    switch (tag) {
        case LXB_TAG_P:
        case LXB_TAG_DIV:
        case LXB_TAG_FIGURE:
        case LXB_TAG_FIGCAPTION:
        case LXB_TAG_BLOCKQUOTE:
        case LXB_TAG_PRE:
        case LXB_TAG_UL:
        case LXB_TAG_OL:
        case LXB_TAG_LI:
        case LXB_TAG_DL:
        case LXB_TAG_DT:
        case LXB_TAG_DD:
        case LXB_TAG_TABLE:
        case LXB_TAG_HR:
            return true;
        default:
            return isHeading(tag);
    }
}

// Newlines the plain text needs around an element; 0 for inline elements.
int breaksAround(lxb_tag_id_t tag) {
    switch (tag) {
        case LXB_TAG_P:
        case LXB_TAG_FIGURE:
        case LXB_TAG_BLOCKQUOTE:
        case LXB_TAG_PRE:
        case LXB_TAG_UL:
        case LXB_TAG_OL:
        case LXB_TAG_DL:
        case LXB_TAG_TABLE:
            return 2;
        case LXB_TAG_DIV:
        case LXB_TAG_FIGCAPTION:
        case LXB_TAG_LI:
        case LXB_TAG_DT:
        case LXB_TAG_DD:
        case LXB_TAG_TR:
        case LXB_TAG_HR:
            return 1;
        default:
            return isHeading(tag) ? 2 : 0;
    }
}

// An open list item or definition is closed by a sibling start tag unless one of these block
// elements lies in between.
bool shieldsListItem(lxb_tag_id_t tag) {
    return tag != LXB_TAG_DIV && tag != LXB_TAG_P &&
           lxb_html_tag_is_category(tag, LXB_NS_HTML, LXB_HTML_TAG_CATEGORY_SPECIAL);
}

QLatin1String tagName(lxb_tag_id_t tag) {
    size_t length = 0;
    const lxb_char_t* name = lxb_tag_name_by_id(tag, &length);
    return QLatin1String(reinterpret_cast<const char*>(name), static_cast<qsizetype>(length));
}

QString escape(const QString& source, bool quotes) {
    const QString text = normalizedText(source);
    QString out;
    out.reserve(text.size() + text.size() / 16);
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        switch (c.unicode()) {
            case u'&':
                out += QLatin1String("&amp;");
                break;
            case u'<':
                out += QLatin1String("&lt;");
                break;
            case u'>':
                out += QLatin1String("&gt;");
                break;
            case u'"':
                out += quotes ? QLatin1String("&quot;") : QLatin1String("\"");
                break;
            case u'\'':
                out += quotes ? QLatin1String("&#39;") : QLatin1String("'");
                break;
            default:
                out += c;
        }
    }
    return out;
}

bool countsAsOneWord(char32_t codePoint) {
    switch (QChar::script(codePoint)) {
        case QChar::Script_Han:
        case QChar::Script_Hiragana:
        case QChar::Script_Katakana:
            return true;
        default:
            return false;
    }
}

}  // namespace

QString normalizedText(const QString& text) {
    QString out;
    out.reserve(text.size());
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (c == u'\r') {
            if (i + 1 >= text.size() || text.at(i + 1) != u'\n') {
                out += u'\n';
            }
        } else if (c == u'\f' || c == u'\v') {
            out += u' ';
        } else if (c.unicode() >= 0x20 || c == u'\n' || c == u'\t') {
            out += c;
        }
    }
    return out;
}

QString escapeText(const QString& text) {
    return escape(text, false);
}

QString escapeAttribute(const QString& value) {
    return escape(value, true);
}

QString attributeText(QLatin1String name, const QString& value) {
    return u' ' + name + QLatin1String("=\"") + escapeAttribute(value) + u'"';
}

int countWords(const QString& text) {
    int words = 0;
    bool inWord = false;
    for (qsizetype i = 0; i < text.size(); ++i) {
        char32_t codePoint = text.at(i).unicode();
        if (text.at(i).isHighSurrogate() && i + 1 < text.size() &&
            text.at(i + 1).isLowSurrogate()) {
            codePoint = QChar::surrogateToUcs4(text.at(i), text.at(i + 1));
            ++i;
        }
        if (QChar::isSpace(codePoint)) {
            inWord = false;
        } else if (countsAsOneWord(codePoint)) {
            ++words;
            inWord = false;
        } else if (!inWord && QChar::isLetterOrNumber(codePoint)) {
            ++words;
            inWord = true;
        }
    }
    return words;
}

void PlainTextBuilder::append(const QString& text, bool keepNewlines) {
    for (const QChar c : text) {
        if (c.isSpace()) {
            if (keepNewlines && c == u'\n') {
                addBreak();
            }
            space_ = true;
            continue;
        }
        // Control characters, soft hyphens and byte order marks would split words in the index.
        if (c.unicode() < 0x20 || c.unicode() == 0x7F || c.unicode() == 0xAD ||
            c.unicode() == 0xFEFF) {
            continue;
        }
        if (!text_.isEmpty()) {
            if (breaks_ > 0) {
                text_.append(QString(breaks_, u'\n'));
            } else if (space_) {
                text_.append(u' ');
            }
        }
        breaks_ = 0;
        space_ = false;
        text_.append(c);
    }
}

void PlainTextBuilder::requireBreaks(int count) {
    breaks_ = std::max(breaks_, count);
}

void PlainTextBuilder::addBreak() {
    breaks_ = std::min(breaks_ + 1, 2);
}

bool HtmlWriter::canOpen(lxb_tag_id_t tag) const {
    if (stack_.size() >= kMaxOutputDepth) {
        return false;
    }
    const lxb_tag_id_t top = current();
    if (top == LXB_TAG_TABLE) {
        return isTableSection(tag);
    }
    if (isTableSection(top)) {
        return tag == LXB_TAG_TR;
    }
    if (top == LXB_TAG_TR) {
        return isCell(tag);
    }
    if (isTableSection(tag) || tag == LXB_TAG_TR || isCell(tag)) {
        return false;
    }
    if (isHeading(tag) && isHeading(top)) {
        return false;
    }

    const bool endsParagraph = closesParagraph(tag);
    const bool isListItem = tag == LXB_TAG_LI;
    const bool isDefinition = tag == LXB_TAG_DT || tag == LXB_TAG_DD;
    bool itemShielded = false;
    for (qsizetype i = stack_.size() - 1; i >= 0; --i) {
        const lxb_tag_id_t open = stack_.at(i);
        if (isCell(open)) {
            break;  // A table cell isolates its content from everything outside it.
        }
        if (endsParagraph && open == LXB_TAG_P) {
            return false;
        }
        if (tag == LXB_TAG_A && open == LXB_TAG_A) {
            return false;
        }
        if (!itemShielded) {
            if ((isListItem && open == LXB_TAG_LI) ||
                (isDefinition && (open == LXB_TAG_DT || open == LXB_TAG_DD))) {
                return false;
            }
            itemShielded = shieldsListItem(open);
        }
    }
    return true;
}

bool HtmlWriter::open(lxb_tag_id_t tag, const QString& attributes) {
    if (!canOpen(tag)) {
        return false;
    }
    html_ += u'<' + tagName(tag) + attributes + u'>';
    plain_.requireBreaks(breaksAround(tag));
    if (isCell(tag)) {
        plain_.addSpace();
    }
    stack_.append(tag);
    afterPreStart_ = tag == LXB_TAG_PRE;
    return true;
}

void HtmlWriter::close() {
    const lxb_tag_id_t tag = stack_.takeLast();
    html_ += QLatin1String("</") + tagName(tag) + u'>';
    plain_.requireBreaks(breaksAround(tag));
    afterPreStart_ = false;
}

void HtmlWriter::writeVoid(lxb_tag_id_t tag, const QString& attributes) {
    if (isTableStructure(current()) || (closesParagraph(tag) && !canOpen(tag))) {
        return;
    }
    html_ += u'<' + tagName(tag) + attributes + u'>';
    if (tag == LXB_TAG_BR) {
        plain_.addBreak();
    } else {
        plain_.requireBreaks(breaksAround(tag));
    }
    afterPreStart_ = false;
}

void HtmlWriter::writeText(const QString& source) {
    QString text = normalizedText(source);
    QString escaped = escapeText(text);
    const qsizetype room = std::max<qsizetype>(kMaxOutputLength - html_.size(), 0);
    if (escaped.size() > room) {
        // No character escapes to more than six, so the shortened text always fits. That keeps the
        // cut in the same place when the output is sanitized again.
        qsizetype cut = room / 6;
        if (cut > 0 && text.at(cut - 1).isHighSurrogate()) {
            --cut;
        }
        text.truncate(cut);
        escaped = escapeText(text);
        full_ = true;
    }
    if (escaped.isEmpty()) {
        return;
    }
    if (isTableStructure(current())) {
        // Only whitespace may appear here; the parser moved real text out of the table.
        if (escaped.trimmed().isEmpty()) {
            html_ += escaped;
        }
        return;
    }
    // A parser drops one newline right after <pre>, so a real leading newline is doubled.
    if (afterPreStart_ && escaped.startsWith(u'\n')) {
        html_ += u'\n';
    }
    afterPreStart_ = false;
    html_ += escaped;

    // Media fallback text ("your browser does not support...") is not part of the article.
    if (!inside(LXB_TAG_VIDEO) && !inside(LXB_TAG_AUDIO)) {
        plain_.append(text, inside(LXB_TAG_PRE));
    }
}

void HtmlWriter::writeRaw(const QString& html) {
    html_ += html;
    afterPreStart_ = false;
}

lxb_tag_id_t HtmlWriter::current() const {
    return stack_.isEmpty() ? static_cast<lxb_tag_id_t>(LXB_TAG__UNDEF) : stack_.constLast();
}

}  // namespace tide::core::html
