// URL and srcset validation for untrusted HTML attributes.
#pragma once

#include <QString>
#include <QUrl>
#include <QVector>

#include <optional>

namespace tide::core::html {

// Longer URLs are dropped: no real link needs them, and data smuggled in one is repeated per tag.
inline constexpr qsizetype kMaxUrlLength = 8192;

// Resolves an untrusted `href`/`src` against `base`. Returns an absolute http/https URL with a
// host, or an empty URL when the input is anything else.
QUrl resolveWebUrl(const QString& raw, const QUrl& base);

// As above, and also accepts mailto: with an address.
QUrl resolveLinkUrl(const QString& raw, const QUrl& base);

// The serialized form written into HTML. Resolving it again yields the same string.
QString encodedUrl(const QUrl& url);

struct SrcsetCandidate {
    QUrl url;
    int width = 0;         // From a `640w` descriptor; 0 when absent.
    double density = 1.0;  // From a `2x` descriptor.
};

// Valid candidates in source order; anything malformed or not http/https is skipped.
QVector<SrcsetCandidate> parseSrcset(const QString& raw, const QUrl& base);

QString formatSrcset(const QVector<SrcsetCandidate>& candidates);

// Index of the candidate best suited to an 800-1200 px column, or nullopt when empty: the widest
// inside that range, else the narrowest above it, else the widest below. The first one wins a tie.
std::optional<qsizetype> bestCandidate(const QVector<SrcsetCandidate>& candidates);

}  // namespace tide::core::html
