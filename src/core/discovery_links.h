// Finds the feeds and icons a web page advertises in its <link> elements.
//
// HTML parsing lives in tide_core, which must not depend on the services layer. Declaring the
// interface here lets both layers name it and lets tests mock it.
#pragma once

#include <QString>
#include <QUrl>
#include <QVector>

namespace tide {

class IDiscoveryLinkExtractor {
public:
    virtual ~IDiscoveryLinkExtractor() = default;

    // Both return absolute http/https URLs in document order without duplicates, resolved against
    // the page's <base href> when it has one and `baseUrl` otherwise.

    // <link rel="alternate"> with a feed type: RSS, Atom, JSON Feed, or plain application/json
    // when the URL itself looks like a feed. Callers still have to fetch and parse each one.
    virtual QVector<QUrl> feedLinks(const QString& html, const QUrl& baseUrl) const = 0;

    // <link rel="icon">, "shortcut icon" and "apple-touch-icon".
    virtual QVector<QUrl> iconLinks(const QString& html, const QUrl& baseUrl) const = 0;
};

namespace core {

struct DiscoveryLinks {
    QUrl baseUrl;  // What relative links on the page resolve against.
    QVector<QUrl> feeds;
    QVector<QUrl> icons;
};

// One parse for callers that need both lists.
DiscoveryLinks extractDiscoveryLinks(const QString& html, const QUrl& baseUrl);

// Stateless and thread-safe.
class DiscoveryLinkExtractor final : public IDiscoveryLinkExtractor {
public:
    QVector<QUrl> feedLinks(const QString& html, const QUrl& baseUrl) const override;
    QVector<QUrl> iconLinks(const QString& html, const QUrl& baseUrl) const override;
};

}  // namespace core
}  // namespace tide
