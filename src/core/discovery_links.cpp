#include "core/discovery_links.h"

#include <QStringList>

#include "core/html_dom.h"
#include "core/html_url.h"

namespace tide::core {
namespace {

bool looksLikeFeedUrl(const QUrl& url) {
    const QString tail = (url.path() + u'?' + url.query()).toLower();
    return tail.contains(QLatin1String("feed")) || tail.contains(QLatin1String("rss")) ||
           tail.contains(QLatin1String("atom"));
}

bool isFeedType(const QString& rawType, const QUrl& url) {
    const QString type = rawType.section(u';', 0, 0).trimmed().toLower();
    if (type == QLatin1String("application/rss+xml") ||
        type == QLatin1String("application/atom+xml") ||
        type == QLatin1String("application/feed+json")) {
        return true;
    }
    // Sites also use this type for API endpoints that are not feeds.
    return type == QLatin1String("application/json") && looksLikeFeedUrl(url);
}

void appendUnique(QVector<QUrl>* urls, const QUrl& url) {
    if (!urls->contains(url)) {
        urls->append(url);
    }
}

// A page cannot legitimately advertise more than a handful; this bounds the duplicate check and
// the number of requests a hostile page can trigger.
constexpr qsizetype kMaxLinks = 64;

}  // namespace

DiscoveryLinks extractDiscoveryLinks(const QString& html, const QUrl& baseUrl) {
    DiscoveryLinks links;
    links.baseUrl = baseUrl;
    const html::Document document(html, html::ParseMode::Document);
    lxb_dom_node_t* root = document.root();
    if (root == nullptr) {
        return links;
    }
    links.baseUrl = html::documentBase(root, baseUrl);

    for (lxb_dom_node_t* node = root; node != nullptr; node = html::nextNode(node, root)) {
        if (!html::isHtmlTag(node, LXB_TAG_LINK)) {
            continue;
        }
        const QUrl url = html::resolveWebUrl(html::attribute(node, "href"), links.baseUrl);
        if (url.isEmpty()) {
            continue;
        }
        const QStringList rel = html::attribute(node, "rel").simplified().toLower().split(u' ');
        if (rel.contains(QLatin1String("alternate")) && links.feeds.size() < kMaxLinks &&
            isFeedType(html::attribute(node, "type"), url)) {
            appendUnique(&links.feeds, url);
        }
        const bool isIcon = rel.contains(QLatin1String("icon")) ||
                            rel.contains(QLatin1String("apple-touch-icon")) ||
                            rel.contains(QLatin1String("apple-touch-icon-precomposed"));
        if (isIcon && links.icons.size() < kMaxLinks) {
            appendUnique(&links.icons, url);
        }
    }
    return links;
}

QVector<QUrl> DiscoveryLinkExtractor::feedLinks(const QString& html, const QUrl& baseUrl) const {
    return extractDiscoveryLinks(html, baseUrl).feeds;
}

QVector<QUrl> DiscoveryLinkExtractor::iconLinks(const QString& html, const QUrl& baseUrl) const {
    return extractDiscoveryLinks(html, baseUrl).icons;
}

}  // namespace tide::core
