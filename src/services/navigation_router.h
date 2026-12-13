// Launch-argument routing seam (01 §7, 06 §7).
//
// The primary instance turns an IPC message or a macOS QFileOpenEvent into a NavigationRequest
// value; this header is the whole parsing contract. Phase 4 supplies the NavigationRouter
// implementation that raises MainWindow and walks to the requested article or feed — nothing
// here needs Qt Gui or Widgets, so the headless tests drive it directly.
#pragma once

#include <QString>
#include <QUrl>

#include <optional>

namespace tide::services {

enum class NavigationKind { Activate, Article, Feed, Subscribe, ImportOpml };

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
//   tide://subscribe?url=<enc>   Subscribe (http/https target only)
//   <path>.opml or file:<path>   ImportOpml
//   ACTIVATE, or an empty string Activate
// Anything else — including a subscribe link whose target is not http(s), because 06 §7 keeps
// a drive-by subscription behind a confirmation dialog — is std::nullopt. Only a `file:` URL or
// a scheme-less path can be an ImportOpml: a remote or `javascript:` `.opml` is not a local file.
std::optional<NavigationRequest> parseNavigationArgument(const QString& argument);

// Lower-case name for a kind, for log records and test failure messages.
const char* navigationKindName(NavigationKind kind) noexcept;

// Phase 4 implements this over MainWindow; tests record the requests they receive.
class NavigationRouter {
public:
    virtual ~NavigationRouter() = default;

    // Always called on the thread that owns the guard (the main thread).
    virtual void navigate(const NavigationRequest& request) = 0;
};

}  // namespace tide::services
