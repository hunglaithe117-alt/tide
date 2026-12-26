// The `dashboard_widget` table, plus the reads behind the briefing and the dashboard: unread counts
// per view, saved-search headlines and the briefing's article window.
// per view, saved-search headlines and the briefing's article window.
#pragma once

#include <QHash>
#include <QString>
#include <QVector>

#include <optional>

#include "core/search_query.h"
#include "core/types.h"
#include "storage/database.h"

namespace tide::storage {

enum class DashboardWidgetKind { Feed, Folder, Tag, SavedSearch, SmartView };

inline constexpr int kMaxDashboardColumnSpan = 3;
inline constexpr int kMaxDashboardItems = 100;

struct DashboardWidget {
    qint64 id = 0;
    DashboardWidgetKind kind = DashboardWidgetKind::SmartView;
    QString title;       // Empty: the view uses the source's current name.
    QString configJson;  // {"id": 5}, or {"view": "unread"} for a smart view.
    int position = 0;
    int columnSpan = 1;  // 1..kMaxDashboardColumnSpan.
    int maxItems = 10;   // 1..kMaxDashboardItems.
    qint64 createdAt = 0;
};

// One article inside the briefing window, with what grouping needs.
struct BriefingRow {
    tide::ArticleListItem item;
    std::optional<qint64> folderId;
};

class DashboardRepository {
public:
    explicit DashboardRepository(Database& db);

    // In grid order.
    std::optional<StorageError> list(QVector<DashboardWidget>* out);
    // Appended after the last widget, whatever `widget.position` says.
    std::optional<StorageError> insert(const DashboardWidget& widget, qint64* id);
    // Title, source, span and item count. Never the position.
    std::optional<StorageError> update(const DashboardWidget& widget);
    std::optional<StorageError> remove(qint64 widgetId);
    // Numbers the widgets in this order, in one transaction. Widgets not named keep their relative
    // order after the named ones.
    std::optional<StorageError> reorder(const QVector<qint64>& widgetIds);

    // Whether the starter widgets were created once. They must not come back after the user has
    // deleted them all.
    std::optional<StorageError> isSeeded(bool* seeded);
    std::optional<StorageError> markSeeded();

    // Visible unread articles in a view. Not for Scope::Kind::Search or Digest.
    std::optional<StorageError> unreadCount(const tide::Scope& scope, qint64 todayStart,
                                            int* count);
    std::optional<StorageError> unreadIds(const tide::Scope& scope, qint64 todayStart,
                                          QVector<qint64>* out);

    // A saved search as a view, newest first. A query with a name filter that did not resolve to
    // one row matches nothing.
    std::optional<StorageError> searchHeadlines(const core::SearchQuery& query, int limit,
                                                QVector<tide::ArticleListItem>* out);
    std::optional<StorageError> searchUnreadCount(const core::SearchQuery& query, int* count);
    std::optional<StorageError> searchUnreadIds(const core::SearchQuery& query,
                                                QVector<qint64>* out);

    // The newest visible articles published at or after `since`.
    std::optional<StorageError> briefingRows(qint64 since, int limit, QVector<BriefingRow>* out);
    // The tags of every visible article published at or after `since`, by article id.
    std::optional<StorageError> tagIdsSince(qint64 since, QHash<qint64, QVector<qint64>>* out);

private:
    Database& db_;
};

}  // namespace tide::storage
