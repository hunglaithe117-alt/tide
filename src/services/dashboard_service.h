// The dashboard: a grid of cards, each showing the newest articles of one feed, folder, tag, saved
// search or built-in view.
//
// Lives on the UI thread; all reading and writing happens on the storage thread.
#pragma once

#include <QFuture>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

#include <functional>
#include <optional>

#include "core/types.h"
#include "storage/repositories/dashboard_repository.h"
#include "storage/repositories/saved_search_repository.h"

namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

// What a card shows. `view` is set for a smart view ("all", "unread", "today" or "starred"),
// `id` for every other kind.
struct DashboardSource {
    storage::DashboardWidgetKind kind = storage::DashboardWidgetKind::SmartView;
    qint64 id = 0;
    QString view;

    // The `config_json` form. fromJson() returns nullopt for anything malformed.
    QString toJson() const;
    static std::optional<DashboardSource> fromJson(storage::DashboardWidgetKind kind,
                                                   const QString& json);
};

struct DashboardCard {
    storage::DashboardWidget widget;
    // False when the feed, folder, tag or search was deleted. The card stays until removed.
    bool sourceExists = false;
    QString title;  // The widget's own title, or the source's current name.
    int unreadCount = 0;
    QVector<tide::ArticleListItem> items;
    // Feeds to fetch for "refresh". Empty means all feeds.
    QVector<qint64> feedIds;
};

struct DashboardSnapshot {
    QVector<DashboardCard> cards;
    QString error;  // Empty on success.
};

// Everything a card can show, for the "add card" dialog.
struct DashboardSources {
    QVector<tide::Folder> folders;
    QVector<tide::Feed> feeds;
    QVector<tide::Tag> tags;
    QVector<storage::SavedSearch> searches;
};

class DashboardService : public QObject {
    Q_OBJECT

public:
    using Clock = std::function<qint64()>;  // Epoch seconds.

    // `engine` must be started and outlive the service.
    explicit DashboardService(storage::StorageEngine& engine, Clock now = {},
                              QObject* parent = nullptr);

    // Creates the starter cards the first time it runs on a database.
    QFuture<DashboardSnapshot> load();
    QFuture<DashboardSources> sources();

    // Each result is an error message, empty on success; success also emits changed().
    // An empty title means "use the source's name".
    QFuture<QString> add(const DashboardSource& source, const QString& title, int columnSpan,
                         int maxItems);
    QFuture<QString> update(const storage::DashboardWidget& widget);
    QFuture<QString> remove(qint64 widgetId);
    QFuture<QString> reorder(const QVector<qint64>& widgetIds);

    // Every unread article of the card's source, also what the card has no room to show. Pass them
    // to ArticleActions::markRead().
    QFuture<QVector<qint64>> unreadIds(const storage::DashboardWidget& widget);

    static QString smartViewName(const QString& view);

signals:
    // Cards, articles or feeds changed. Sent at most twice a second.
    void changed();

private:
    using Write = std::function<std::optional<storage::StorageError>(storage::Database&)>;
    QFuture<QString> write(Write body);

    storage::StorageEngine& engine_;
    Clock now_;
    QTimer changeTimer_;
};

}  // namespace tide::services
