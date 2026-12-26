// Presents plain text that has no title or markup of its own: posts, captions, event notes.
#pragma once

#include <QString>

namespace tide::core {

// A headline for a post without one: its first line, cut between words. Empty for blank text.
QString titleFromText(const QString& text);

// Escaped text in paragraphs, with http(s) addresses turned into links.
QString linkedTextHtml(const QString& text);

}  // namespace tide::core
