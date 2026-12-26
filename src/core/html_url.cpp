#include "core/html_url.h"

#include <QStringList>

#include <cmath>

namespace tide::core::html {
namespace {

constexpr qsizetype kMaxSrcsetCandidates = 32;
constexpr int kMaxSrcsetWidth = 100000;
constexpr int kPreferredMinWidth = 800;
constexpr int kPreferredMaxWidth = 1200;
// A density candidate has no width. 600 px per unit puts 2x inside the preferred range.
constexpr double kWidthPerDensity = 600.0;

bool isAsciiSpace(QChar c) {
    return c == u' ' || c == u'\t' || c == u'\n' || c == u'\r' || c == u'\f';
}

// Browsers ignore tabs and newlines inside a scheme, so "java\nscript:" has to be judged without
// them. Other control characters never belong in a URL.
QString withoutControls(const QString& raw) {
    QString cleaned;
    cleaned.reserve(raw.size());
    for (const QChar c : raw) {
        if (c.unicode() > 0x1F && c.unicode() != 0x7F) {
            cleaned.append(c);
        }
    }
    return cleaned.trimmed();
}

QUrl resolve(const QString& raw, const QUrl& base, bool allowMailto) {
    const QString cleaned = withoutControls(raw);
    if (cleaned.isEmpty() || cleaned.size() > kMaxUrlLength) {
        return {};
    }
    QUrl url(cleaned, QUrl::TolerantMode);
    if (!url.isValid()) {
        return {};
    }
    if (url.isRelative()) {
        url = base.resolved(url);
    }

    const QString scheme = url.scheme();
    const bool web = (scheme == QLatin1String("http") || scheme == QLatin1String("https")) &&
                     !url.host().isEmpty();
    const bool mail = allowMailto && scheme == QLatin1String("mailto") && !url.path().isEmpty();
    if (!web && !mail) {
        return {};
    }

    // Accept only a URL whose serialized form parses back to itself.
    const QString encoded = encodedUrl(url);
    if (encoded.size() > kMaxUrlLength) {
        return {};
    }
    const QUrl reparsed(encoded, QUrl::TolerantMode);
    if (!reparsed.isValid() || encodedUrl(reparsed) != encoded) {
        return {};
    }
    return reparsed;
}

// Applies one descriptor; false means the candidate is invalid.
bool applyDescriptor(const QString& descriptor, SrcsetCandidate* candidate) {
    const QString number = descriptor.chopped(1);
    bool ok = false;
    if (descriptor.endsWith(u'w')) {
        candidate->width = number.toInt(&ok);
        return ok && candidate->width > 0 && candidate->width <= kMaxSrcsetWidth;
    }
    if (descriptor.endsWith(u'x')) {
        candidate->density = number.toDouble(&ok);
        return ok && std::isfinite(candidate->density) && candidate->density >= 0.01 &&
               candidate->density <= 100.0;
    }
    // "h" is a retired descriptor that browsers accept and ignore.
    if (descriptor.endsWith(u'h')) {
        number.toInt(&ok);
        return ok;
    }
    return false;
}

double effectiveWidth(const SrcsetCandidate& candidate) {
    return candidate.width > 0 ? candidate.width : candidate.density * kWidthPerDensity;
}

// Lower tiers are better; inside a tier `closer` says which width wins.
int widthTier(double width) {
    if (width >= kPreferredMinWidth && width <= kPreferredMaxWidth) {
        return 0;
    }
    return width > kPreferredMaxWidth ? 1 : 2;
}

bool isBetterWidth(double candidate, double current) {
    const int candidateTier = widthTier(candidate);
    const int currentTier = widthTier(current);
    if (candidateTier != currentTier) {
        return candidateTier < currentTier;
    }
    return candidateTier == 1 ? candidate < current : candidate > current;
}

}  // namespace

QUrl resolveWebUrl(const QString& raw, const QUrl& base) {
    return resolve(raw, base, false);
}

QUrl resolveLinkUrl(const QString& raw, const QUrl& base) {
    return resolve(raw, base, true);
}

QString encodedUrl(const QUrl& url) {
    return url.toString(QUrl::FullyEncoded);
}

QVector<SrcsetCandidate> parseSrcset(const QString& raw, const QUrl& base) {
    QVector<SrcsetCandidate> candidates;
    const qsizetype size = raw.size();
    qsizetype pos = 0;
    while (pos < size && candidates.size() < kMaxSrcsetCandidates) {
        while (pos < size && (isAsciiSpace(raw.at(pos)) || raw.at(pos) == u',')) {
            ++pos;
        }
        const qsizetype urlStart = pos;
        while (pos < size && !isAsciiSpace(raw.at(pos))) {
            ++pos;
        }
        QString url = raw.mid(urlStart, pos - urlStart);
        if (url.isEmpty()) {
            break;
        }

        // A comma inside a URL belongs to it; only a trailing one ends the candidate.
        QString descriptors;
        if (url.endsWith(u',')) {
            while (url.endsWith(u',')) {
                url.chop(1);
            }
        } else {
            const qsizetype comma = raw.indexOf(u',', pos);
            const qsizetype end = comma < 0 ? size : comma;
            descriptors = raw.mid(pos, end - pos).simplified();
            pos = end;
        }

        SrcsetCandidate candidate;
        candidate.url = resolveWebUrl(url, base);
        bool valid = !candidate.url.isEmpty();
        const QStringList parts = descriptors.split(u' ', Qt::SkipEmptyParts);
        for (const QString& part : parts) {
            valid = valid && applyDescriptor(part, &candidate);
        }
        // A trailing comma would be read as a separator when the output is parsed again.
        if (valid && !encodedUrl(candidate.url).endsWith(u',')) {
            candidates.append(candidate);
        }
    }
    return candidates;
}

QString formatSrcset(const QVector<SrcsetCandidate>& candidates) {
    QStringList parts;
    parts.reserve(candidates.size());
    for (const SrcsetCandidate& candidate : candidates) {
        QString part = encodedUrl(candidate.url);
        const QString density = QString::number(candidate.density, 'g', 4);
        if (candidate.width > 0) {
            part += QStringLiteral(" %1w").arg(candidate.width);
        } else if (density != QLatin1String("1")) {
            part += u' ' + density + u'x';
        }
        parts.append(part);
    }
    return parts.join(QStringLiteral(", "));
}

std::optional<qsizetype> bestCandidate(const QVector<SrcsetCandidate>& candidates) {
    std::optional<qsizetype> best;
    for (qsizetype i = 0; i < candidates.size(); ++i) {
        if (!best.has_value() ||
            isBetterWidth(effectiveWidth(candidates.at(i)), effectiveWidth(candidates.at(*best)))) {
            best = i;
        }
    }
    return best;
}

}  // namespace tide::core::html
