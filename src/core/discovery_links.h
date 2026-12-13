// Feed autodiscovery link extraction (03 §4).
//
// FeedFinder (tide_services) needs to pull `<link rel="alternate">` candidates out of a
// landing page, but HTML parsing lives in tide_core on lexbor (01 §2), and tide_core must not
// depend on the services layer. The abstract interface is the seam: it is declared here where
// both layers can name it, implemented by tide_core in T3.3, and mocked in tests.
#pragma once

#include <QString>
#include <QUrl>
#include <QVector>

namespace tide {

class IDiscoveryLinkExtractor {
public:
    virtual ~IDiscoveryLinkExtractor() = default;

    // Returns candidate feed URLs found in `html`, in document order, resolved against
    // `baseUrl` (03 §4 step 3). Callers still have to validate each candidate with
    // FeedParser before offering it (03 §4 step 6), so no filtering by type happens here.
    virtual QVector<QUrl> feedLinks(const QString& html, const QUrl& baseUrl) const = 0;
};

}  // namespace tide
