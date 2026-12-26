// Canonical output side of the HTML allowlist: escaping, nesting rules and plain text.
#pragma once

#include <QLatin1String>
#include <QString>
#include <QVector>

#include <lexbor/tag/tag.h>

namespace tide::core::html {

// Deeper elements are unwrapped. Staying well under the parser's own limits keeps the output
// stable when it is parsed again.
inline constexpr qsizetype kMaxOutputDepth = 100;

// Output stops growing here. Resolving short relative URLs can multiply the size of a document.
inline constexpr qsizetype kMaxOutputLength = 10 * 1024 * 1024;

// Removes control characters and turns carriage returns into newlines, because a parser would
// rewrite them anyway.
QString normalizedText(const QString& text);

// `& < >` for text, plus both quotes for attribute values. Both normalize their input first.
QString escapeText(const QString& text);
QString escapeAttribute(const QString& value);

// ` name="escaped value"`.
QString attributeText(QLatin1String name, const QString& value);

// Words separated by whitespace that contain a letter or digit. Han and kana characters count one
// each, since those scripts do not separate words.
int countWords(const QString& text);

// Collects readable text: single spaces, at most one blank line between blocks.
class PlainTextBuilder {
public:
    void append(const QString& text, bool keepNewlines);
    void requireBreaks(int count);  // At least `count` newlines before the next text.
    void addBreak();                // One more newline, up to a blank line.
    void addSpace() { space_ = true; }

    QString take() { return std::move(text_); }

private:
    QString text_;
    int breaks_ = 0;
    bool space_ = false;
};

// Writes allowlisted elements. open() refuses a tag that an HTML parser would not place at the
// current position, for example a <p> inside a <p>; without that check, parsing the output again
// would give a different tree.
class HtmlWriter {
public:
    // Returns false and writes nothing when `tag` cannot be opened here; its content may still be
    // written. On success the caller must close() it.
    bool open(lxb_tag_id_t tag, const QString& attributes);
    void close();

    // <br>, <hr>, <img> and <source>.
    void writeVoid(lxb_tag_id_t tag, const QString& attributes);

    // Text that no longer fits below kMaxOutputLength is cut.
    void writeText(const QString& text);

    // True once nothing but closing tags should be written.
    bool isFull() const { return full_ || html_.size() >= kMaxOutputLength; }

    // Trusted markup built by the caller, written as is and absent from the plain text.
    void writeRaw(const QString& html);

    // The innermost open tag, LXB_TAG__UNDEF at the top level.
    lxb_tag_id_t current() const;

    QString takeHtml() { return std::move(html_); }
    QString takePlainText() { return plain_.take(); }

private:
    bool canOpen(lxb_tag_id_t tag) const;
    bool inside(lxb_tag_id_t tag) const { return stack_.contains(tag); }

    QString html_;
    PlainTextBuilder plain_;
    QVector<lxb_tag_id_t> stack_;
    bool afterPreStart_ = false;
    bool full_ = false;  // Text has been cut.
};

}  // namespace tide::core::html
