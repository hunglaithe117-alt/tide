#include "services/briefing_service.h"

#include <QDateTime>
#include <QHash>

#include <algorithm>
#include <chrono>
#include <limits>
#include <map>
#include <optional>
#include <tuple>
#include <utility>

#include "storage/repositories/dashboard_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/tag_repository.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

using storage::BriefingRow;
using storage::StorageError;

struct FolderPlace {
    int order = 0;  // Depth-first position in the folder tree.
    QString path;
};

// `folders` comes in sibling order. A folder that sits in a cycle is never reached and keeps no
// place, which files its feeds under "unfiled" instead of looping.
QHash<qint64, FolderPlace> placeFolders(const QVector<Folder>& folders) {
    QHash<qint64, QVector<const Folder*>> children;
    for (const Folder& folder : folders) children[folder.parentId.value_or(0)].append(&folder);

    QHash<qint64, FolderPlace> places;
    const std::function<void(qint64, const QString&)> visit = [&](qint64 parent,
                                                                  const QString& prefix) {
        for (const Folder* folder : children.value(parent)) {
            const QString path = prefix + folder->name;
            places.insert(folder->id, {static_cast<int>(places.size()), path});
            visit(folder->id, path + QStringLiteral(" / "));
        }
    };
    visit(0, QString());
    return places;
}

void appendItem(BriefingGroup& group, const ArticleListItem& item) {
    if (!item.isRead) ++group.unread;
    group.items.append(item);
}

void sortItems(BriefingGroup& group) {
    std::stable_sort(group.items.begin(), group.items.end(),
                     [](const ArticleListItem& a, const ArticleListItem& b) {
                         return std::make_tuple(!a.isStarred, !a.hasTags) <
                                std::make_tuple(!b.isStarred, !b.hasTags);
                     });
}

QVector<BriefingSection> groupByFeed(const QVector<BriefingRow>& rows,
                                     const QVector<Folder>& folders, const QVector<Feed>& feeds) {
    const QHash<qint64, FolderPlace> places = placeFolders(folders);

    // Feeds in sidebar order; list() returns them by folder, then position.
    QHash<qint64, int> feedOrder;
    for (const Feed& feed : feeds) {
        feedOrder.insert(feed.id, static_cast<int>(feedOrder.size()));
    }

    struct SectionBuild {
        BriefingSection section;
        std::map<int, BriefingGroup> groups;
    };
    constexpr int kUnfiledOrder = std::numeric_limits<int>::max();
    std::map<int, SectionBuild> sections;
    for (const BriefingRow& row : rows) {
        const auto place = row.folderId ? places.constFind(*row.folderId) : places.constEnd();
        const bool filed = place != places.constEnd();
        SectionBuild& build = sections[filed ? place->order : kUnfiledOrder];
        build.section.key =
            filed ? QStringLiteral("folder:%1").arg(*row.folderId) : QStringLiteral("unfiled");
        if (filed) build.section.title = place->path;

        BriefingGroup& group = build.groups[feedOrder.value(row.item.feedId, kUnfiledOrder)];
        group.key = QStringLiteral("feed:%1").arg(row.item.feedId);
        group.title = row.item.feedTitle;
        appendItem(group, row.item);
    }

    QVector<BriefingSection> result;
    for (auto& [order, build] : sections) {
        for (auto& [feed, group] : build.groups) {
            sortItems(group);
            build.section.groups.append(group);
        }
        result.append(build.section);
    }
    return result;
}

QVector<BriefingSection> groupByTag(const QVector<BriefingRow>& rows, const QVector<Tag>& tags,
                                    const QHash<qint64, QVector<qint64>>& tagIds) {
    QHash<qint64, BriefingGroup> byTag;
    BriefingGroup untagged;
    untagged.key = QStringLiteral("untagged");
    untagged.title = BriefingService::tr("No tag");
    for (const BriefingRow& row : rows) {
        const QVector<qint64> ids = tagIds.value(row.item.id);
        for (const qint64 id : ids) appendItem(byTag[id], row.item);
        if (ids.isEmpty()) appendItem(untagged, row.item);
    }

    BriefingSection section;
    section.key = QStringLiteral("tags");
    for (const Tag& tag : tags) {
        const auto found = byTag.find(tag.id);
        if (found == byTag.end()) continue;
        found->key = QStringLiteral("tag:%1").arg(tag.id);
        found->title = tag.name;
        sortItems(*found);
        section.groups.append(*found);
    }
    if (!untagged.items.isEmpty()) {
        sortItems(untagged);
        section.groups.append(untagged);
    }
    if (section.groups.isEmpty()) return {};
    return {section};
}

Briefing buildBriefing(storage::Database& db, qint64 since, BriefingGrouping grouping) {
    Briefing briefing;
    briefing.since = since;
    const auto failed = [&briefing](const std::optional<StorageError>& error) {
        if (error) briefing.error = error->message;
        return error.has_value();
    };

    storage::DashboardRepository repository(db);
    QVector<BriefingRow> rows;
    if (failed(repository.briefingRows(since, kMaxBriefingArticles + 1, &rows))) return briefing;
    if (rows.size() > kMaxBriefingArticles) {
        rows.resize(kMaxBriefingArticles);
        briefing.truncated = true;
    }

    if (grouping == BriefingGrouping::Tag) {
        QVector<Tag> tags;
        QHash<qint64, QVector<qint64>> tagIds;
        if (failed(storage::TagRepository(db).list(&tags))) return briefing;
        if (failed(repository.tagIdsSince(since, &tagIds))) return briefing;
        briefing.sections = groupByTag(rows, tags, tagIds);
    } else {
        QVector<Folder> folders;
        QVector<Feed> feeds;
        if (failed(storage::FolderRepository(db).list(&folders))) return briefing;
        if (failed(storage::FeedRepository(db).list(&feeds))) return briefing;
        briefing.sections = groupByFeed(rows, folders, feeds);
    }

    briefing.articleCount = static_cast<int>(rows.size());
    briefing.unreadCount = static_cast<int>(std::count_if(
        rows.begin(), rows.end(), [](const BriefingRow& row) { return !row.item.isRead; }));
    return briefing;
}

}  // namespace

QVector<qint64> BriefingGroup::articleIds() const {
    QVector<qint64> ids;
    ids.reserve(items.size());
    for (const ArticleListItem& item : items) ids.append(item.id);
    return ids;
}

BriefingService::BriefingService(storage::StorageEngine& engine, Clock now, QObject* parent)
    : QObject(parent), engine_(engine), now_(std::move(now)) {
    if (!now_) now_ = [] { return QDateTime::currentSecsSinceEpoch(); };

    changeTimer_.setSingleShot(true);
    changeTimer_.setInterval(std::chrono::milliseconds(500));
    connect(&changeTimer_, &QTimer::timeout, this, &BriefingService::changed);
    if (storage::StorageSignals* source = engine_.storageSignals()) {
        // Not restarted by later signals, so a long refresh still updates the view as it goes.
        const auto schedule = [this] {
            if (!changeTimer_.isActive()) changeTimer_.start();
        };
        connect(source, &storage::StorageSignals::articlesInserted, this, schedule);
        connect(source, &storage::StorageSignals::articlesChanged, this, schedule);
        connect(source, &storage::StorageSignals::articlesRemoved, this, schedule);
        connect(source, &storage::StorageSignals::feedsChanged, this, schedule);
    }
}

qint64 BriefingService::windowStart(BriefingWindow window, qint64 now) {
    constexpr qint64 kDay = 24 * 60 * 60;
    switch (window) {
        case BriefingWindow::Today:
            break;
        case BriefingWindow::Last24Hours:
            return now - kDay;
        case BriefingWindow::Last7Days:
            return now - 7 * kDay;
    }
    return QDateTime::fromSecsSinceEpoch(now).date().startOfDay().toSecsSinceEpoch();
}

QFuture<Briefing> BriefingService::build(BriefingWindow window, BriefingGrouping grouping) {
    const qint64 since = windowStart(window, now_());
    return engine_.submit(storage::StoragePriority::Interactive,
                          [since, grouping](storage::StorageContext& context) {
                              return buildBriefing(context.db, since, grouping);
                          });
}

}  // namespace tide::services
