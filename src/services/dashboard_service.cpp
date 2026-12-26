#include "services/dashboard_service.h"

#include <QDateTime>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <chrono>
#include <utility>

#include "core/log.h"
#include "core/search_query.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/tag_repository.h"
#include "storage/repositories/transaction.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

using storage::DashboardWidget;
using storage::DashboardWidgetKind;
using storage::StorageError;

const QString kViewAll = QStringLiteral("all");
const QString kViewUnread = QStringLiteral("unread");
const QString kViewToday = QStringLiteral("today");
const QString kViewStarred = QStringLiteral("starred");

qint64 localMidnight(qint64 now) {
    return QDateTime::fromSecsSinceEpoch(now).date().startOfDay().toSecsSinceEpoch();
}

std::optional<Scope> smartViewScope(const QString& view) {
    if (view == kViewAll) return Scope::all();
    if (view == kViewUnread) return Scope::unread();
    if (view == kViewToday) return Scope::today();
    if (view == kViewStarred) return Scope::starred();
    return std::nullopt;
}

std::optional<StorageError> loadSources(storage::Database& db, DashboardSources* out) {
    if (auto error = storage::FolderRepository(db).list(&out->folders)) return error;
    if (auto error = storage::FeedRepository(db).list(&out->feeds)) return error;
    if (auto error = storage::TagRepository(db).list(&out->tags)) return error;
    return storage::SavedSearchRepository(db).list(&out->searches);
}

// Exact names, ignoring case.
class NameResolver final : public core::ISearchNameResolver {
public:
    explicit NameResolver(const DashboardSources& sources) : sources_(sources) {}

    QVector<qint64> feedIds(const QString& name) const override {
        return matching(sources_.feeds, name, [](const Feed& feed) { return feed.displayTitle(); });
    }
    QVector<qint64> folderIds(const QString& name) const override {
        return matching(sources_.folders, name, [](const Folder& folder) { return folder.name; });
    }
    QVector<qint64> tagIds(const QString& name) const override {
        return matching(sources_.tags, name, [](const Tag& tag) { return tag.name; });
    }

private:
    template <typename Row, typename NameOf>
    static QVector<qint64> matching(const QVector<Row>& rows, const QString& name, NameOf nameOf) {
        QVector<qint64> ids;
        for (const Row& row : rows) {
            if (nameOf(row).compare(name, Qt::CaseInsensitive) == 0) ids.append(row.id);
        }
        return ids;
    }

    const DashboardSources& sources_;
};

core::SearchQuery parseSearch(const QString& text, const DashboardSources& sources, qint64 now) {
    const NameResolver resolver(sources);
    core::SearchParseContext context;
    context.now = now;
    context.resolver = &resolver;
    return core::parseSearchQuery(text, context);
}

template <typename Row>
const Row* findRow(const QVector<Row>& rows, qint64 id) {
    const auto found =
        std::find_if(rows.begin(), rows.end(), [id](const Row& row) { return row.id == id; });
    return found == rows.end() ? nullptr : &*found;
}

// What a card reads from: a scope, or a search for a saved search.
struct ResolvedSource {
    QString name;
    Scope scope;
    std::optional<core::SearchQuery> search;
    QVector<qint64> feedIds;
};

// nullopt when the source no longer exists or the stored configuration is unreadable.
std::optional<ResolvedSource> resolveSource(const DashboardWidget& widget,
                                            const DashboardSources& sources, qint64 now,
                                            storage::Database& db) {
    const auto source = DashboardSource::fromJson(widget.kind, widget.configJson);
    if (!source) return std::nullopt;

    ResolvedSource resolved;
    switch (source->kind) {
        case DashboardWidgetKind::SmartView:
            resolved.name = DashboardService::smartViewName(source->view);
            resolved.scope = *smartViewScope(source->view);
            return resolved;
        case DashboardWidgetKind::Feed: {
            const Feed* feed = findRow(sources.feeds, source->id);
            if (feed == nullptr) return std::nullopt;
            resolved.name = feed->displayTitle();
            resolved.scope = Scope::feed(feed->id);
            resolved.feedIds = {feed->id};
            return resolved;
        }
        case DashboardWidgetKind::Folder: {
            const Folder* folder = findRow(sources.folders, source->id);
            if (folder == nullptr) return std::nullopt;
            resolved.name = folder->name;
            resolved.scope = Scope::folder(folder->id, true);
            QVector<qint64> folderIds;
            if (storage::FolderRepository(db).descendantIds(folder->id, true, &folderIds)) {
                return std::nullopt;
            }
            for (const Feed& feed : sources.feeds) {
                if (feed.folderId && folderIds.contains(*feed.folderId)) {
                    resolved.feedIds.append(feed.id);
                }
            }
            return resolved;
        }
        case DashboardWidgetKind::Tag: {
            const Tag* tag = findRow(sources.tags, source->id);
            if (tag == nullptr) return std::nullopt;
            resolved.name = tag->name;
            resolved.scope = Scope::tag(tag->id);
            return resolved;
        }
        case DashboardWidgetKind::SavedSearch: {
            const storage::SavedSearch* search = findRow(sources.searches, source->id);
            if (search == nullptr) return std::nullopt;
            resolved.name = search->name;
            resolved.search = parseSearch(search->query, sources, now);
            return resolved;
        }
    }
    return std::nullopt;
}

std::optional<StorageError> fillCard(storage::Database& db, const DashboardSources& sources,
                                     qint64 now, DashboardCard* card) {
    const auto resolved = resolveSource(card->widget, sources, now, db);
    card->sourceExists = resolved.has_value();
    card->title = card->widget.title;
    if (!resolved) return std::nullopt;
    if (card->title.isEmpty()) card->title = resolved->name;
    card->feedIds = resolved->feedIds;

    storage::DashboardRepository dashboard(db);
    if (resolved->search) {
        if (auto error =
                dashboard.searchHeadlines(*resolved->search, card->widget.maxItems, &card->items)) {
            return error;
        }
        return dashboard.searchUnreadCount(*resolved->search, &card->unreadCount);
    }

    ArticleQuery query;
    query.scope = resolved->scope;
    query.limit = card->widget.maxItems;
    storage::PageFilter filter;
    filter.todayStart = localMidnight(now);
    if (auto error = storage::ArticleRepository(db).page(query, filter, &card->items)) {
        return error;
    }
    return dashboard.unreadCount(resolved->scope, filter.todayStart, &card->unreadCount);
}

// Unread, today, starred, and the first folder when there is one.
std::optional<StorageError> seedStarterCards(storage::Database& db, const DashboardSources& sources,
                                             qint64 now) {
    storage::Transaction transaction(db, "dashboard starter cards");
    if (auto error = transaction.failure()) return error;
    storage::DashboardRepository repository(db);

    QVector<DashboardSource> starters;
    for (const QString& view : {kViewUnread, kViewToday, kViewStarred}) {
        starters.append({DashboardWidgetKind::SmartView, 0, view});
    }
    if (sources.folders.isEmpty()) {
        starters.append({DashboardWidgetKind::SmartView, 0, kViewAll});
    } else {
        starters.append({DashboardWidgetKind::Folder, sources.folders.first().id, {}});
    }
    for (const DashboardSource& source : starters) {
        DashboardWidget widget;
        widget.kind = source.kind;
        widget.configJson = source.toJson();
        widget.createdAt = now;
        widget.maxItems = 5;
        qint64 id = 0;
        if (auto error = repository.insert(widget, &id)) return error;
    }
    if (auto error = repository.markSeeded()) return error;
    return transaction.commit();
}

DashboardSnapshot loadSnapshot(storage::Database& db, qint64 now) {
    DashboardSnapshot snapshot;
    const auto failed = [&snapshot](const std::optional<StorageError>& error) {
        if (error) snapshot.error = error->message;
        return error.has_value();
    };

    DashboardSources sources;
    if (failed(loadSources(db, &sources))) return snapshot;
    storage::DashboardRepository repository(db);
    bool seeded = false;
    if (failed(repository.isSeeded(&seeded))) return snapshot;
    if (!seeded && failed(seedStarterCards(db, sources, now))) return snapshot;

    QVector<DashboardWidget> widgets;
    if (failed(repository.list(&widgets))) return snapshot;
    for (const DashboardWidget& widget : std::as_const(widgets)) {
        DashboardCard card;
        card.widget = widget;
        if (failed(fillCard(db, sources, now, &card))) return snapshot;
        snapshot.cards.append(card);
    }
    return snapshot;
}

DashboardWidget clamped(DashboardWidget widget) {
    widget.title = widget.title.trimmed();
    widget.columnSpan = std::clamp(widget.columnSpan, 1, storage::kMaxDashboardColumnSpan);
    widget.maxItems = std::clamp(widget.maxItems, 1, storage::kMaxDashboardItems);
    return widget;
}

}  // namespace

QString DashboardSource::toJson() const {
    QJsonObject object;
    if (kind == DashboardWidgetKind::SmartView) {
        object.insert(QStringLiteral("view"), view);
    } else {
        object.insert(QStringLiteral("id"), id);
    }
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

std::optional<DashboardSource> DashboardSource::fromJson(DashboardWidgetKind kind,
                                                         const QString& json) {
    const QJsonObject object = QJsonDocument::fromJson(json.toUtf8()).object();
    DashboardSource source;
    source.kind = kind;
    if (kind == DashboardWidgetKind::SmartView) {
        source.view = object.value(QLatin1String("view")).toString();
        if (!smartViewScope(source.view)) return std::nullopt;
        return source;
    }
    source.id = object.value(QLatin1String("id")).toInteger();
    if (source.id <= 0) return std::nullopt;
    return source;
}

DashboardService::DashboardService(storage::StorageEngine& engine, Clock now, QObject* parent)
    : QObject(parent), engine_(engine), now_(std::move(now)) {
    if (!now_) now_ = [] { return QDateTime::currentSecsSinceEpoch(); };

    changeTimer_.setSingleShot(true);
    changeTimer_.setInterval(std::chrono::milliseconds(500));
    connect(&changeTimer_, &QTimer::timeout, this, &DashboardService::changed);
    if (storage::StorageSignals* source = engine_.storageSignals()) {
        const auto schedule = [this] {
            if (!changeTimer_.isActive()) changeTimer_.start();
        };
        connect(source, &storage::StorageSignals::articlesInserted, this, schedule);
        connect(source, &storage::StorageSignals::articlesChanged, this, schedule);
        connect(source, &storage::StorageSignals::articlesRemoved, this, schedule);
        connect(source, &storage::StorageSignals::feedsChanged, this, schedule);
    }
}

QString DashboardService::smartViewName(const QString& view) {
    if (view == kViewUnread) return tr("Unread");
    if (view == kViewToday) return tr("Today");
    if (view == kViewStarred) return tr("Starred");
    return tr("All posts");
}

QFuture<DashboardSnapshot> DashboardService::load() {
    return engine_.submit(
        storage::StoragePriority::Interactive,
        [now = now_()](storage::StorageContext& context) { return loadSnapshot(context.db, now); });
}

QFuture<DashboardSources> DashboardService::sources() {
    return engine_.submit(storage::StoragePriority::Interactive,
                          [](storage::StorageContext& context) {
                              DashboardSources sources;
                              if (const auto error = loadSources(context.db, &sources)) {
                                  core::Logger::get("ui")->error("dashboard sources: {}",
                                                                 error->message.toStdString());
                              }
                              return sources;
                          });
}

QFuture<QString> DashboardService::write(Write body) {
    return engine_
        .submit(storage::StoragePriority::Interactive,
                [body = std::move(body)](storage::StorageContext& context) {
                    const auto error = body(context.db);
                    return error ? error->message : QString();
                })
        .then(this, [this](const QString& error) {
            if (error.isEmpty()) emit changed();
            return error;
        });
}

QFuture<QString> DashboardService::add(const DashboardSource& source, const QString& title,
                                       int columnSpan, int maxItems) {
    DashboardWidget widget;
    widget.kind = source.kind;
    widget.title = title;
    widget.configJson = source.toJson();
    widget.columnSpan = columnSpan;
    widget.maxItems = maxItems;
    widget.createdAt = now_();
    return write([widget = clamped(widget)](storage::Database& db) {
        qint64 id = 0;
        return storage::DashboardRepository(db).insert(widget, &id);
    });
}

QFuture<QString> DashboardService::update(const DashboardWidget& widget) {
    return write([widget = clamped(widget)](storage::Database& db) {
        return storage::DashboardRepository(db).update(widget);
    });
}

QFuture<QString> DashboardService::remove(qint64 widgetId) {
    return write([widgetId](storage::Database& db) {
        return storage::DashboardRepository(db).remove(widgetId);
    });
}

QFuture<QString> DashboardService::reorder(const QVector<qint64>& widgetIds) {
    return write([widgetIds](storage::Database& db) {
        return storage::DashboardRepository(db).reorder(widgetIds);
    });
}

QFuture<QVector<qint64>> DashboardService::unreadIds(const DashboardWidget& widget) {
    return engine_.submit(
        storage::StoragePriority::Interactive,
        [widget, now = now_()](storage::StorageContext& context) {
            QVector<qint64> ids;
            DashboardSources sources;
            auto error = loadSources(context.db, &sources);
            if (!error) {
                if (const auto resolved = resolveSource(widget, sources, now, context.db)) {
                    storage::DashboardRepository repository(context.db);
                    error = resolved->search
                                ? repository.searchUnreadIds(*resolved->search, &ids)
                                : repository.unreadIds(resolved->scope, localMidnight(now), &ids);
                }
            }
            if (error) {
                core::Logger::get("ui")->error("dashboard unread: {}",
                                               error->message.toStdString());
            }
            return ids;
        });
}

}  // namespace tide::services
