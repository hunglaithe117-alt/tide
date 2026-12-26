// Parsing of launch arguments into navigation requests. Needs no Qt Gui or Widgets, so headless
// tests can drive it directly.
#pragma once

#include <QString>
#include <QUrl>

#include <optional>

namespace tide::services {

enum class NavigationKind { Activate, Article, Feed, Subscribe, ImportOpml, Search };

struct NavigationRequest {
    NavigationKind kind = NavigationKind::Activate;
    qint64 articleId = 0;  // Article only; a positive `article.id`.
    qint64 feedId = 0;     // Feed only; a positive `feed.id`.
    QUrl subscribeUrl;     // Subscribe only; always http or https.
    QString opmlPath;      // ImportOpml only; a local path.
    QString source;        // The argument this was parsed from, for diagnostics.

    bool isValid() const noexcept;
};

// Reads one launch argument:
//   tide://article/<id>          Article
//   tide://feed/<id>             Feed
//   tide://search/<name>         Search (a saved search, by name)
//   tide://subscribe?url=<enc>   Subscribe (http/https target only)
//   <path>.opml or file:<path>   ImportOpml
//   ACTIVATE, or an empty string Activate
// Anything else is std::nullopt. A remote or `javascript:` `.opml` is not a local file.
std::optional<NavigationRequest> parseNavigationArgument(const QString& argument);

// Lower-case name for a kind, for log records and test failure messages.
const char* navigationKindName(NavigationKind kind) noexcept;

// Raises the UI for a request; tests record the requests they receive.
class NavigationRouter {
public:
    virtual ~NavigationRouter() = default;

    // Always called on the thread that owns the guard (the main thread).
    virtual void navigate(const NavigationRequest& request) = 0;
};

}  // namespace tide::services
