// Small text conversions for feed fields: entity decoding, and HTML to and from plain text.
//
// The plain text made here is only for titles and short summaries. It is not a sanitizer: treat
// the result as text and escape it before it is displayed as HTML.
#pragma once

#include <QString>
#include <QStringView>

namespace tide::core {

// The character behind "nbsp", "#160" or "#xA0" (the part between '&' and ';'), or an empty
// string when the name is unknown.
QString decodeEntityName(QStringView name);

// Decodes "&name;" and "&#n;". Unknown references are kept as they are.
QString decodeHtmlEntities(const QString& text);

// Whitespace runs become one space, the ends are trimmed and control characters are removed.
// `maxLength` limits the result without splitting a surrogate pair; -1 means unlimited.
QString collapseWhitespace(const QString& text, qsizetype maxLength = -1);

// Text content of an HTML fragment, collapsed. Script and style bodies are dropped.
// `maxLength` works as above.
QString htmlToPlainText(const QString& html, qsizetype maxLength = -1);

// RSS never says whether a title is text or HTML. Entities and common inline tags are resolved,
// anything else in angle brackets ("std::vector<int>") is kept as text.
QString ambiguousTitleToText(const QString& title);

// Escaped text in <p> elements, split at blank lines; single line breaks become <br>.
QString plainTextToHtml(const QString& text);

}  // namespace tide::core
