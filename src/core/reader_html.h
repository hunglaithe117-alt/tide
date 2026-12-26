// Rewrites stored article HTML into what QTextBrowser can show. It ignores <picture>, srcset,
// <video> and <audio>, so those would otherwise vanish from the article.
#pragma once

#include <QLatin1String>
#include <QString>
#include <QUrl>
#include <QVector>

#include <optional>

#include "core/types.h"

namespace tide::core {

// Class names in the generated HTML, shared with the reader stylesheet.
namespace reader_class {
inline constexpr QLatin1String kMediaCard{"media-card"};
inline constexpr QLatin1String kMediaPoster{"media-card__poster"};
inline constexpr QLatin1String kMediaTitle{"media-card__title"};
inline constexpr QLatin1String kImagePlaceholder{"image-placeholder"};
}  // namespace reader_class

struct ReaderHtmlOptions {
    // False replaces every image with a "Click to load" link.
    bool loadRemoteImages = true;
    // Images the user has clicked; shown even when loadRemoteImages is false.
    QVector<QUrl> allowedImages;
    // Appended below the article as cards, in order. Image attachments and media the article
    // already shows are skipped.
    QVector<Enclosure> enclosures;
};

// Pure and thread-safe. The input goes through the sanitizer's allowlist again, so the output is
// safe to display whatever the caller passes in.
QString prepareHtmlForTextBrowser(const QString& sanitizedHtml, const QUrl& baseUrl,
                                  const ReaderHtmlOptions& options = {});

// The image behind a "Click to load" link, or nullopt when `link` is an ordinary link. Article
// content cannot produce such a link itself.
std::optional<QUrl> imageFromPlaceholderLink(const QUrl& link);

}  // namespace tide::core
