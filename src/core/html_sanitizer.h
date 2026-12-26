// Turns untrusted feed or page HTML into the only HTML the app stores and renders.
#pragma once

#include <QString>
#include <QUrl>
#include <QVector>

namespace tide::core {

struct SanitizeResult {
    QString sanitizedHtml;  // Allowlisted tags and attributes only, canonically escaped.
    QString plainText;      // For full-text search and speech. No markup.
    QString excerpt;        // Single line, <= 240 chars, cut between words.
    int wordCount = 0;
    QVector<QUrl> imageUrls;  // Absolute http/https, in document order, no duplicates.
    bool truncated = false;   // The input hit a size limit; the result covers its beginning.
    QString error;            // Set, with every other field empty, when parsing failed outright.
};

class HtmlSanitizer {
public:
    // Thread-safe and pure. Relative URLs resolve against `articleBaseUrl`; without a usable base
    // they are dropped. Sanitizing the output again returns it unchanged.
    static SanitizeResult sanitize(const QString& rawHtml, const QUrl& articleBaseUrl);
};

}  // namespace tide::core
