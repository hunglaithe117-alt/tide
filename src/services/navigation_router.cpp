#include "services/navigation_router.h"

#include <QUrlQuery>

namespace tide::services {
namespace {

constexpr const char* kActivate = "ACTIVATE";

bool isHttpUrl(const QUrl& url) {
    const QString scheme = url.scheme().toLower();
    return (scheme == QLatin1String("http") || scheme == QLatin1String("https"))
        && !url.host().isEmpty();
}

std::optional<qint64> parsePositiveId(const QString& text) {
    bool ok = false;
    const qint64 id = text.toLongLong(&ok);
    if (!ok || id <= 0) return std::nullopt;
    return id;
}

// Only a local .opml file is an import.
std::optional<NavigationRequest> opmlRequest(const QString& argument, const QString& path) {
    if (!path.endsWith(QLatin1String(".opml"), Qt::CaseInsensitive)) return std::nullopt;
    NavigationRequest request;
    request.kind = NavigationKind::ImportOpml;
    request.opmlPath = path;
    request.source = argument;
    return request;
}

std::optional<NavigationRequest> deepLinkRequest(const QString& argument) {
    const QUrl url(argument);
    if (url.scheme().compare(QLatin1String("tide"), Qt::CaseInsensitive) != 0) {
        return std::nullopt;
    }

    const QString host = url.host().toLower();
    // The id is the only path segment: `/42`. A longer path is not a link this build made.
    const QString segment = url.path().mid(1);
    if (segment.contains(QLatin1Char('/'))) return std::nullopt;

    NavigationRequest request;
    request.source = argument;
    if (host == QLatin1String("article")) {
        const std::optional<qint64> id = parsePositiveId(segment);
        if (!id.has_value()) return std::nullopt;
        request.kind = NavigationKind::Article;
        request.articleId = *id;
        return request;
    }
    if (host == QLatin1String("search")) {
        if (segment.isEmpty()) return std::nullopt;
        request.kind = NavigationKind::Search;
        return request;
    }
    if (host == QLatin1String("feed")) {
        const std::optional<qint64> id = parsePositiveId(segment);
        if (!id.has_value()) return std::nullopt;
        request.kind = NavigationKind::Feed;
        request.feedId = *id;
        return request;
    }
    if (host == QLatin1String("subscribe")) {
        const QString target =
            QUrlQuery(url).queryItemValue(QStringLiteral("url"), QUrl::FullyDecoded);
        const QUrl subscribeUrl(target);
        // The add-feed dialog is pre-filled; never subscribe silently. A javascript: or file:
        // target is not a feed, so it is dropped before it reaches a dialog.
        if (!isHttpUrl(subscribeUrl)) return std::nullopt;
        request.kind = NavigationKind::Subscribe;
        request.subscribeUrl = subscribeUrl;
        return request;
    }
    return std::nullopt;
}

}  // namespace

bool NavigationRequest::isValid() const noexcept {
    switch (kind) {
        case NavigationKind::Activate: return true;
        case NavigationKind::Article: return articleId > 0;
        case NavigationKind::Feed: return feedId > 0;
        case NavigationKind::Subscribe: return isHttpUrl(subscribeUrl);
        case NavigationKind::ImportOpml: return !opmlPath.isEmpty();
        case NavigationKind::Search: return !source.isEmpty();
    }
    return false;
}

std::optional<NavigationRequest> parseNavigationArgument(const QString& argument) {
    const QString text = argument.trimmed();

    NavigationRequest activate;
    activate.kind = NavigationKind::Activate;
    activate.source = text;
    if (text.isEmpty() || text.compare(QLatin1String(kActivate), Qt::CaseInsensitive) == 0) {
        return activate;
    }

    if (text.startsWith(QLatin1String("tide:"), Qt::CaseInsensitive)) {
        return deepLinkRequest(text);
    }

    // A local file may arrive as a file: URL or as a path with no scheme. Anything else (http(s),
    // javascript:, data:) is a remote or executable URL, never a local .opml to import.
    const QUrl url(text);
    if (url.scheme().compare(QLatin1String("file"), Qt::CaseInsensitive) == 0) {
        const QString path = url.toLocalFile();
        if (path.isEmpty()) return std::nullopt;  // file:// has no path to import.
        return opmlRequest(text, path);
    }
    if (!url.scheme().isEmpty()) return std::nullopt;
    // A bare relative or absolute path. Whether it exists is the importer's business: a missing
    // file is reported to the user, while a non-local URL must never become one.
    return opmlRequest(text, text);
}

const char* navigationKindName(NavigationKind kind) noexcept {
    switch (kind) {
        case NavigationKind::Activate: return "activate";
        case NavigationKind::Article: return "article";
        case NavigationKind::Feed: return "feed";
        case NavigationKind::Subscribe: return "subscribe";
        case NavigationKind::ImportOpml: return "import-opml";
        case NavigationKind::Search: return "search";
    }
    return "unknown";
}

}  // namespace tide::services
