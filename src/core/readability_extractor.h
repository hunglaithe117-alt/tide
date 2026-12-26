// Finds the article inside a full web page, for feeds that ship only a teaser.
#pragma once

#include <QString>
#include <QUrl>

#include "core/html_sanitizer.h"

namespace tide::core {

struct ReadabilityResult {
    bool ok = false;         // False when the page has nothing that looks like an article.
    SanitizeResult content;  // Already sanitized, like any feed body.
    QString error;           // Why ok is false.
};

class ReadabilityExtractor {
public:
    // Thread-safe and pure. Relative URLs resolve against the page's <base href> when present,
    // else against `articleUrl`, which should be the URL after redirects.
    static ReadabilityResult extract(const QString& pageHtml, const QUrl& articleUrl);

    // Whether an extraction is enough of an improvement to show instead of the feed's own text:
    // at least 60 words and 1.3 times the original.
    static bool isImprovement(int extractedWords, int originalWords);
};

}  // namespace tide::core
