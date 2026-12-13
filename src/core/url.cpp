#include "core/url.h"

#include <QByteArray>
#include <QChar>
#include <QLatin1String>
#include <QPair>
#include <QStringList>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>

namespace tide::core {
namespace {

bool isHttpScheme(const QString& scheme) {
    return scheme == QLatin1String("http") || scheme == QLatin1String("https");
}

// Step 4: only the port that the scheme implies is dropped; 8080 stays part of the identity.
bool isDefaultPort(const QString& scheme, int port) {
    return (scheme == QLatin1String("http") && port == 80)
        || (scheme == QLatin1String("https") && port == 443);
}

// Step 7's tracking list. Matching is case-insensitive on the decoded key and exact, so
// "utm_source" goes while "utm" and "ref" stay: a feed that legitimately takes `ref` must not
// lose the parameter that selects its variant.
bool isTrackingParameter(const QString& key) {
    const QString lowerKey = key.toLower();
    return lowerKey.startsWith(QLatin1String("utm_"))
        || lowerKey == QLatin1String("fbclid")
        || lowerKey == QLatin1String("gclid")
        || lowerKey == QLatin1String("mc_cid")
        || lowerKey == QLatin1String("mc_eid")
        || lowerKey == QLatin1String("ref_src");
}

// Step 6: resolves "." and ".." segments, maps an empty path to "/", and strips trailing
// slashes from non-root paths.
//
// Operates on the percent-encoded path so that an encoded separator ("%2F") is never mistaken
// for a segment boundary, and only literal "." / ".." segments are resolved, as RFC 3986
// §5.2.4 requires.
QString normalizePath(const QString& encodedPath) {
    const bool absolute = encodedPath.startsWith(QLatin1Char('/'));
    const QStringList segments =
        (absolute ? encodedPath.mid(1) : encodedPath).split(QLatin1Char('/'));

    QStringList resolved;
    resolved.reserve(segments.size());
    for (const QString& segment : segments) {
        if (segment == QLatin1String(".")) continue;
        if (segment == QLatin1String("..")) {
            // ".." above the root stays at the root; a relative path keeps the leading "..".
            if (!resolved.isEmpty() && resolved.last() != QLatin1String("..")) {
                resolved.removeLast();
            }
            continue;
        }
        resolved.append(segment);
    }

    QString path = (absolute ? QStringLiteral("/") : QString()) + resolved.join(QLatin1Char('/'));
    // Repeated trailing slashes collapse too, so "/feed//" and "/feed/" both canonicalise to
    // "/feed" and re-canonicalising a key is a no-op.
    while (path.size() > 1 && path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }
    if (path.isEmpty()) return QStringLiteral("/");
    return path;
}

}  // namespace

QString canonicalUrlKey(const QString& rawUrl) {
    // Step 1: trim, then strict parse. fromUserInput() is a UI-dialog convenience and must
    // never decide the identity of a feed that arrived from OPML or feed XML (02 §2.1).
    const QString trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty()) return QString();

    const QUrl parsed(trimmed, QUrl::StrictMode);
    if (!parsed.isValid()) return QString();

    // Step 2.
    const QString scheme = parsed.scheme().toLower();
    if (!isHttpScheme(scheme)) return QString();

    // Step 3, first half. A hostless URL ("http:/feed") has no identity to key on.
    const QString host = parsed.host().toLower();
    if (host.isEmpty()) return QString();

    // An IPv6 literal is not a DNS name: toAce() rejects "::1" outright, and the address is
    // already an exact spelling of the identity. QUrl::setHost() restores the brackets from the
    // unbracketed host, so the "[::1]" form survives serialisation unchanged.
    QString canonicalHost = host;
    if (!host.contains(QLatin1Char(':'))) {
        const QByteArray ace = QUrl::toAce(host);
        if (ace.isEmpty()) return QString();
        canonicalHost = QString::fromLatin1(ace);
    }

    // Built field by field rather than copied, which also drops userinfo: credentials reach a
    // feed through the keychain, not through its identity, and a password must never land in a
    // UNIQUE column that gets logged (01 §6).
    QUrl canonical;
    canonical.setScheme(scheme);
    canonical.setHost(canonicalHost);

    // Step 4.
    if (parsed.port() != -1 && !isDefaultPort(scheme, parsed.port())) {
        canonical.setPort(parsed.port());
    }

    // Step 5.
    canonical.setFragment(QString());

    // Step 6.
    canonical.setPath(normalizePath(parsed.path(QUrl::FullyEncoded)), QUrl::StrictMode);

    // Step 7. The spec does not say whether pairs are sorted before or after percent-decoding;
    // sorting decoded values is the choice made here, because the tracking filter has to match
    // a key the server would decode ("ut%6D_source") and because two encodings of the same
    // semantic value must produce the same key. The decoded values are re-encoded exactly once
    // below: QUrlQuery::setQueryItems() takes text it percent-encodes itself, so handing it a
    // FullyDecoded value would turn "a%26b" into a second "&" separator on the next parse.
    const QList<QPair<QString, QString>> pairs =
        QUrlQuery(parsed).queryItems(QUrl::FullyDecoded);

    QList<QPair<QString, QString>> kept;
    kept.reserve(pairs.size());
    for (const QPair<QString, QString>& pair : pairs) {
        if (isTrackingParameter(pair.first)) continue;
        kept.append(pair);
    }

    // Lexicographic by (key, value), compared case-sensitively as decoded text. A duplicate
    // pair keeps its relative order, which is why the sort is stable.
    std::stable_sort(kept.begin(), kept.end(),
                     [](const QPair<QString, QString>& lhs, const QPair<QString, QString>& rhs) {
                         const int keyOrder =
                             QString::compare(lhs.first, rhs.first, Qt::CaseSensitive);
                         if (keyOrder != 0) return keyOrder < 0;
                         return QString::compare(lhs.second, rhs.second, Qt::CaseSensitive) < 0;
                     });

    if (!kept.isEmpty()) {
        // toPercentEncoding() encodes every reserved delimiter ("&", "=", "#", "%", "+") and
        // leaves the unreserved set alone, so the query is spelled once, deterministically, and
        // parsing it again yields the same decoded pairs.
        QStringList encodedPairs;
        encodedPairs.reserve(kept.size());
        for (const QPair<QString, QString>& pair : kept) {
            encodedPairs.append(QString::fromLatin1(QUrl::toPercentEncoding(pair.first))
                                + QLatin1Char('=')
                                + QString::fromLatin1(QUrl::toPercentEncoding(pair.second)));
        }
        canonical.setQuery(encodedPairs.join(QLatin1Char('&')), QUrl::StrictMode);
    }

    // Step 8. FullyEncoded also normalises percent-encoding to one spelling per character
    // class, so "%7E" and "~" cannot produce two different identities.
    return QString::fromLatin1(canonical.toEncoded(QUrl::FullyEncoded));
}

}  // namespace tide::core
