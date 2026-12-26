#include "core/ready_future.h"
#include "ui/sidebar/sidebar_model.h"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QFont>
#include <QHash>
#include <QMimeData>
#include <QPainter>
#include <QPixmap>
#include <QRegularExpression>
#include <QSet>
#include <QThread>

#include <algorithm>
#include <array>
#include <exception>
#include <limits>
#include <utility>

#include "core/log.h"
#include "services/article_actions.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/rule_repository.h"
#include "storage/repositories/saved_search_repository.h"
#include "storage/repositories/tag_repository.h"
#include "storage/repositories/transaction.h"
#include "storage/storage_engine.h"

namespace tide::ui {
namespace {

using storage::StorageContext;
using storage::StorageError;
using storage::StoragePriority;

constexpr int kIconLogicalPx = 16;
constexpr qreal kIconDpr = 2.0;
constexpr int kMaxDecodedIconPx = 64;
constexpr qint64 kMidnightBufferMs = 50;

// Muted, legible hues for deterministic fallback feed glyphs.
constexpr std::array<QRgb, 8> kGlyphPalette = {
    qRgb(59, 130, 246),   // blue
    qRgb(16, 185, 129),   // emerald
    qRgb(245, 158, 11),   // amber
    qRgb(239, 68, 68),    // rose
    qRgb(139, 92, 246),   // violet
    qRgb(20, 184, 166),   // teal
    qRgb(236, 72, 153),   // pink
    qRgb(99, 102, 241),   // indigo
};

template <typename T>
std::optional<T> futureResult(QFuture<T>& future) {
    if (future.isCanceled()) return std::nullopt;
    if (future.resultCount() > 0) return future.result();
    try {
        future.waitForFinished();
        if (future.resultCount() > 0) return future.result();
    } catch (const std::exception& err) {
        core::Logger::get("ui")->error("sidebar future: {}", err.what());
    }
    return std::nullopt;
}

bool parseSingleId(const QByteArray& bytes, qint64* out) {
    bool ok = false;
    const qint64 value = bytes.trimmed().toLongLong(&ok);
    if (!ok || value <= 0) return false;
    *out = value;
    return true;
}

qint64 startOfDayEpoch(qint64 nowEpoch, const QTimeZone& zone) {
    return QDateTime::fromSecsSinceEpoch(nowEpoch, zone).date().startOfDay(zone).toSecsSinceEpoch();
}

QString placeErrorMessage(storage::PlaceResult result) {
    switch (result) {
    case storage::PlaceResult::Placed:
        return {};
    case storage::PlaceResult::NotFound:
        return QCoreApplication::translate("SidebarModel", "That item no longer exists.");
    case storage::PlaceResult::IntoItself:
        return QCoreApplication::translate(
            "SidebarModel", "A folder cannot be moved into itself or one of its subfolders.");
    case storage::PlaceResult::TooDeep:
        return QCoreApplication::translate("SidebarModel",
                                           "Folders can be nested %1 levels deep at most.")
            .arg(core::kMaxFolderDepth);
    }
    return {};
}

}  // namespace

SidebarModel::SidebarModel(storage::StorageEngine& engine, services::FetchScheduler* scheduler,
                           services::ArticleActions* articleActions, QObject* parent)
    : QAbstractItemModel(parent),
      engine_(engine),
      scheduler_(scheduler),
      articleActions_(articleActions),
      library_(engine, scheduler),
      generation_(std::make_shared<std::atomic<quint64>>(0)),
      now_([] { return QDateTime::currentSecsSinceEpoch(); }),
      zone_(QTimeZone::systemTimeZone()),
      currentTodayStart_(startOfDayEpoch(now_(), zone_)) {
    assertGuiThread();

    if (storage::StorageSignals* changes = engine_.storageSignals()) {
        // Article deltas update unread counts incrementally without reloading the tree (05 §2).
        connect(changes, &storage::StorageSignals::articlesInserted, this,
                [this](const QVector<qint64>&) { requestCounts(); });
        connect(changes, &storage::StorageSignals::articlesChanged, this,
                [this](const QVector<qint64>&) { requestCounts(); });
        connect(changes, &storage::StorageSignals::articlesRemoved, this,
                [this](const QVector<qint64>&) { requestCounts(); });
        connect(changes, &storage::StorageSignals::feedsChanged, this,
                &SidebarModel::requestSnapshot);
    }

    midnightTimer_.setSingleShot(true);
    connect(&midnightTimer_, &QTimer::timeout, this, &SidebarModel::checkMidnight);
    scheduleMidnightTimer();
    requestSnapshot();
}

SidebarModel::~SidebarModel() {
    ++*generation_;
    midnightTimer_.stop();
}

void SidebarModel::assertGuiThread() const {
    Q_ASSERT(!QCoreApplication::instance() || thread() == QCoreApplication::instance()->thread());
    Q_ASSERT(QThread::currentThread() == thread());
}

void SidebarModel::setClock(std::function<qint64()> now, const QTimeZone& zone) {
    assertGuiThread();
    now_ = now ? std::move(now) : [] { return QDateTime::currentSecsSinceEpoch(); };
    zone_ = zone;
    fixedZone_ = true;
    const qint64 nextToday = startOfDayEpoch(now_(), zone_);
    const bool dayChanged = nextToday != currentTodayStart_;
    currentTodayStart_ = nextToday;
    scheduleMidnightTimer();
    if (dayChanged && (loaded_ || snapshotInFlight_)) {
        requestCounts();
    }
}

qint64 SidebarModel::todayStart() const {
    const QTimeZone activeZone = fixedZone_ ? zone_ : QTimeZone::systemTimeZone();
    return startOfDayEpoch(now_(), activeZone);
}

void SidebarModel::scheduleMidnightTimer() {
    const QTimeZone activeZone = fixedZone_ ? zone_ : QTimeZone::systemTimeZone();
    const qint64 nowSec = now_();
    const QDateTime nowDt = QDateTime::fromSecsSinceEpoch(nowSec, activeZone);
    const QDateTime nextMidnight = nowDt.date().addDays(1).startOfDay(activeZone);
    const qint64 msUntil = nowDt.msecsTo(nextMidnight) + kMidnightBufferMs;
    const qint64 clamped =
        std::clamp<qint64>(msUntil, 10, static_cast<qint64>(std::numeric_limits<int>::max()));
    midnightTimer_.start(static_cast<int>(clamped));
}

void SidebarModel::checkMidnight() {
    assertGuiThread();
    const qint64 nextToday = todayStart();
    scheduleMidnightTimer();
    if (nextToday == currentTodayStart_) return;
    currentTodayStart_ = nextToday;
    // Recompute Today count via a counts-only query without reloading the tree (T4.2 #4).
    requestCounts();
}

void SidebarModel::reload() {
    assertGuiThread();
    currentTodayStart_ = todayStart();
    requestSnapshot();
}

void SidebarModel::refreshCounts() {
    assertGuiThread();
    currentTodayStart_ = todayStart();
    requestCounts();
}

void SidebarModel::setDragDropEnabled(bool enabled) {
    assertGuiThread();
    if (dragDropEnabled_ == enabled) return;
    dragDropEnabled_ = enabled;
    emit dragDropEnabledChanged(enabled);
}

// ---- Storage commands ----

void SidebarModel::requestSnapshot() {
    assertGuiThread();
    if (snapshotInFlight_) {
        snapshotPending_ = true;
        return;
    }
    snapshotInFlight_ = true;
    snapshotPending_ = false;
    // A snapshot fetches fresh counts in the same storage command, so any pending counts-only
    // refresh is subsumed by this snapshot.
    countsPending_ = false;
    const quint64 gen = *generation_;
    const qint64 today = todayStart();
    currentTodayStart_ = today;

    engine_
        .submit(StoragePriority::Interactive,
                [today](StorageContext& context) {
                    services::LibrarySnapshot out;
                    std::optional<StorageError> failure =
                        storage::FeedRepository(context.db).list(&out.feeds);
                    if (!failure) {
                        failure = storage::FolderRepository(context.db).list(&out.folders);
                    }
                    if (!failure) {
                        failure = storage::TagRepository(context.db).list(&out.tags);
                    }
                    if (!failure) {
                        failure =
                            storage::SavedSearchRepository(context.db).list(&out.savedSearches);
                    }
                    if (!failure) {
                        failure = storage::LibraryRepository(context.db).counts(today, &out.counts);
                    }
                    if (failure) out.error = failure->message;
                    return out;
                })
        .then(this, [this, gen](QFuture<services::LibrarySnapshot> future) {
            if (gen != *generation_) return;
            snapshotInFlight_ = false;
            const auto snapshot = futureResult(future);
            if (!snapshot) return;
            if (!snapshot->error.isEmpty()) {
                core::Logger::get("ui")->error("sidebar snapshot: {}",
                                               snapshot->error.toStdString());
                emit loadFailed(snapshot->error);
            } else {
                applySnapshot(*snapshot);
            }
            if (snapshotPending_) {
                requestSnapshot();
            } else if (countsPending_) {
                requestCounts();
            }
        });
}

void SidebarModel::requestCounts() {
    assertGuiThread();
    if (countsInFlight_ || snapshotInFlight_) {
        countsPending_ = true;
        return;
    }
    countsInFlight_ = true;
    countsPending_ = false;
    const quint64 gen = *generation_;
    const qint64 today = todayStart();
    currentTodayStart_ = today;

    struct CountsOutcome {
        storage::LibraryCounts counts;
        QString error;
    };

    engine_
        .submit(StoragePriority::Interactive,
                [today](StorageContext& context) {
                    CountsOutcome out;
                    if (auto failure =
                            storage::LibraryRepository(context.db).counts(today, &out.counts)) {
                        out.error = failure->message;
                    }
                    return out;
                })
        .then(this, [this, gen](QFuture<CountsOutcome> future) {
            if (gen != *generation_) return;
            countsInFlight_ = false;
            const auto outcome = futureResult(future);
            if (!outcome) return;
            if (!outcome->error.isEmpty()) {
                core::Logger::get("ui")->error("sidebar counts: {}", outcome->error.toStdString());
            } else {
                applyCounts(outcome->counts);
            }
            if (snapshotPending_) {
                requestSnapshot();
            } else if (countsPending_) {
                requestCounts();
            }
        });
}

// ---- Snapshot & incremental count application ----

void SidebarModel::applySnapshot(const services::LibrarySnapshot& snapshot) {
    assertGuiThread();
    applySavedSearchesDiff(snapshot.savedSearches);
    applyFoldersAndFeedsDiff(snapshot.folders, snapshot.feeds);
    applyTagsDiff(snapshot.tags);
    applyCounts(snapshot.counts);

    const bool firstLoad = !loaded_;
    loaded_ = true;
    if (firstLoad) emit loaded();
}

void SidebarModel::applySavedSearchesDiff(const QVector<storage::SavedSearch>& next) {
    const QModelIndex sectionIdx = indexForSection(Section::SavedSearches);
    QHash<qint64, storage::SavedSearch> targetById;
    QVector<qint64> targetOrder;
    targetOrder.reserve(next.size());
    for (const storage::SavedSearch& s : next) {
        targetById.insert(s.id, s);
        targetOrder.append(s.id);
    }

    // 1. Remove deleted saved searches back-to-front.
    for (int row = static_cast<int>(savedSearchOrder_.size()) - 1; row >= 0; --row) {
        const qint64 id = savedSearchOrder_.at(row);
        if (targetById.contains(id)) continue;
        beginRemoveRows(sectionIdx, row, row);
        savedSearchOrder_.removeAt(row);
        savedSearches_.remove(id);
        endRemoveRows();
    }

    // 2. Insert new saved searches.
    if (savedSearchOrder_.isEmpty() && !targetOrder.isEmpty()) {
        beginInsertRows(sectionIdx, 0, static_cast<int>(targetOrder.size()) - 1);
        for (const qint64 id : targetOrder) {
            savedSearches_.insert(id, SavedSearchNode{targetById.value(id)});
            savedSearchOrder_.append(id);
        }
        endInsertRows();
    } else {
        for (const qint64 id : targetOrder) {
            if (savedSearches_.contains(id)) continue;
            const int pos = static_cast<int>(savedSearchOrder_.size());
            beginInsertRows(sectionIdx, pos, pos);
            savedSearches_.insert(id, SavedSearchNode{targetById.value(id)});
            savedSearchOrder_.append(id);
            endInsertRows();
        }
    }

    // 3. Reorder to match targetOrder (always moving upward: cur > t).
    for (int t = 0; t < static_cast<int>(targetOrder.size()); ++t) {
        const qint64 wanted = targetOrder.at(t);
        const int cur = static_cast<int>(savedSearchOrder_.indexOf(wanted));
        if (cur <= t) continue;
        if (beginMoveRows(sectionIdx, cur, cur, sectionIdx, t)) {
            savedSearchOrder_.removeAt(cur);
            savedSearchOrder_.insert(t, wanted);
            endMoveRows();
        }
    }

    // 4. Patch metadata in place.
    for (int row = 0; row < static_cast<int>(savedSearchOrder_.size()); ++row) {
        const qint64 id = savedSearchOrder_.at(row);
        SavedSearchNode& node = savedSearches_[id];
        const storage::SavedSearch& updated = targetById.value(id);
        if (node.search.name != updated.name || node.search.query != updated.query
            || node.search.position != updated.position || node.search.notify != updated.notify) {
            node.search = updated;
            const QModelIndex idx = index(row, 0, sectionIdx);
            emit dataChanged(idx, idx,
                             {Qt::DisplayRole, Qt::AccessibleTextRole, Qt::ToolTipRole,
                              SavedSearchQueryRole, SavedSearchNotifyRole});
        }
    }
}

void SidebarModel::applyTagsDiff(const QVector<Tag>& next) {
    const QModelIndex sectionIdx = indexForSection(Section::Tags);
    QHash<qint64, Tag> targetById;
    QVector<qint64> targetOrder;
    targetOrder.reserve(next.size());
    for (const Tag& tag : next) {
        targetById.insert(tag.id, tag);
        targetOrder.append(tag.id);
    }

    // 1. Remove deleted tags back-to-front.
    for (int row = static_cast<int>(tagOrder_.size()) - 1; row >= 0; --row) {
        const qint64 id = tagOrder_.at(row);
        if (targetById.contains(id)) continue;
        beginRemoveRows(sectionIdx, row, row);
        tagOrder_.removeAt(row);
        tags_.remove(id);
        unreadByTag_.remove(id);
        endRemoveRows();
    }

    auto makeNode = [](const Tag& tag) {
        TagNode node;
        node.tag = tag;
        node.color = parseTagColor(tag.color);
        node.dotIconReady = false;
        return node;
    };

    // 2. Insert new tags.
    if (tagOrder_.isEmpty() && !targetOrder.isEmpty()) {
        beginInsertRows(sectionIdx, 0, static_cast<int>(targetOrder.size()) - 1);
        for (const qint64 id : targetOrder) {
            tags_.insert(id, makeNode(targetById.value(id)));
            tagOrder_.append(id);
        }
        endInsertRows();
    } else {
        for (const qint64 id : targetOrder) {
            if (tags_.contains(id)) continue;
            const int pos = static_cast<int>(tagOrder_.size());
            beginInsertRows(sectionIdx, pos, pos);
            tags_.insert(id, makeNode(targetById.value(id)));
            tagOrder_.append(id);
            endInsertRows();
        }
    }

    // 3. Reorder to match targetOrder (always moving upward: cur > t).
    for (int t = 0; t < static_cast<int>(targetOrder.size()); ++t) {
        const qint64 wanted = targetOrder.at(t);
        const int cur = static_cast<int>(tagOrder_.indexOf(wanted));
        if (cur <= t) continue;
        if (beginMoveRows(sectionIdx, cur, cur, sectionIdx, t)) {
            tagOrder_.removeAt(cur);
            tagOrder_.insert(t, wanted);
            endMoveRows();
        }
    }

    // 4. Patch changed name/color.
    for (int row = 0; row < static_cast<int>(tagOrder_.size()); ++row) {
        const qint64 id = tagOrder_.at(row);
        TagNode& node = tags_[id];
        const Tag& updated = targetById.value(id);
        if (node.tag.name != updated.name || node.tag.color != updated.color) {
            node.tag = updated;
            node.color = parseTagColor(updated.color);
            node.dotIcon = {};
            node.dotIconReady = false;
            const QModelIndex idx = index(row, 0, sectionIdx);
            emit dataChanged(idx, idx,
                             {Qt::DisplayRole, Qt::DecorationRole, Qt::AccessibleTextRole,
                              TagColorRole, TagColorHexRole});
        }
    }
}

void SidebarModel::applyFoldersAndFeedsDiff(const QVector<Folder>& nextFolders,
                                            const QVector<Feed>& nextFeeds) {
    // Normalize target parents defensively (missing parent or cycle becomes root).
    QHash<qint64, Folder> targetFolders;
    for (const Folder& f : nextFolders) targetFolders.insert(f.id, f);
    for (auto it = targetFolders.begin(); it != targetFolders.end(); ++it) {
        std::optional<qint64> p = it->parentId;
        int steps = 0;
        bool validParent = true;
        while (p.has_value()) {
            if (*p == it->id || !targetFolders.contains(*p) || ++steps > core::kMaxFolderDepth) {
                validParent = false;
                break;
            }
            p = targetFolders.value(*p).parentId;
        }
        if (!validParent) it->parentId = std::nullopt;
    }

    QHash<qint64, Feed> targetFeeds;
    for (Feed f : nextFeeds) {
        if (f.folderId && !targetFolders.contains(*f.folderId)) f.folderId = std::nullopt;
        const qint64 id = f.id;
        targetFeeds.insert(id, std::move(f));
    }

    // Build target sibling order maps (position, alphabetical tiebreak, id).
    QHash<qint64, QVector<qint64>> targetChildFolders;
    QVector<qint64> targetRootFolders;
    for (const Folder& f : std::as_const(targetFolders)) {
        if (f.parentId) targetChildFolders[*f.parentId].append(f.id);
        else targetRootFolders.append(f.id);
    }
    const auto sortFolders = [&targetFolders](QVector<qint64>& ids) {
        std::sort(ids.begin(), ids.end(), [&](qint64 a, qint64 b) {
            const Folder& fa = targetFolders.value(a);
            const Folder& fb = targetFolders.value(b);
            if (fa.position != fb.position) return fa.position < fb.position;
            const int cmp = fa.name.compare(fb.name, Qt::CaseInsensitive);
            return cmp != 0 ? cmp < 0 : a < b;
        });
    };
    sortFolders(targetRootFolders);
    for (auto it = targetChildFolders.begin(); it != targetChildFolders.end(); ++it) {
        sortFolders(it.value());
    }

    QHash<qint64, QVector<qint64>> targetChildFeeds;
    QVector<qint64> targetRootFeeds;
    for (const Feed& f : std::as_const(targetFeeds)) {
        if (f.folderId) targetChildFeeds[*f.folderId].append(f.id);
        else targetRootFeeds.append(f.id);
    }
    const auto sortFeeds = [&targetFeeds](QVector<qint64>& ids) {
        std::sort(ids.begin(), ids.end(), [&](qint64 a, qint64 b) {
            const Feed& fa = targetFeeds.value(a);
            const Feed& fb = targetFeeds.value(b);
            if (fa.position != fb.position) return fa.position < fb.position;
            const int cmp = fa.displayTitle().compare(fb.displayTitle(), Qt::CaseInsensitive);
            return cmp != 0 ? cmp < 0 : a < b;
        });
    };
    sortFeeds(targetRootFeeds);
    for (auto it = targetChildFeeds.begin(); it != targetChildFeeds.end(); ++it) {
        sortFeeds(it.value());
    }

    // Fast path for initial empty tree: batch-insert parent by parent in target order.
    if (folders_.isEmpty() && feeds_.isEmpty()) {
        std::function<void(std::optional<qint64>)> insertSubtree =
            [&](std::optional<qint64> parentId) {
                const QVector<qint64>& subFolders =
                    parentId ? targetChildFolders.value(*parentId) : targetRootFolders;
                const QVector<qint64>& subFeeds =
                    parentId ? targetChildFeeds.value(*parentId) : targetRootFeeds;
                const int total = static_cast<int>(subFolders.size() + subFeeds.size());
                if (total == 0) return;
                const QModelIndex pIdx = parentIndexFor(parentId);
                beginInsertRows(pIdx, 0, total - 1);
                QVector<qint64>& folderList = childFolderList(parentId);
                QVector<qint64>& feedList = childFeedList(parentId);
                folderList.reserve(subFolders.size());
                for (const qint64 fid : subFolders) {
                    FolderNode node;
                    node.folder = targetFolders.value(fid);
                    folders_.insert(fid, std::move(node));
                    folderList.append(fid);
                }
                feedList.reserve(subFeeds.size());
                for (const qint64 feedId : subFeeds) {
                    FeedNode node;
                    node.feed = targetFeeds.value(feedId);
                    feeds_.insert(feedId, std::move(node));
                    feedList.append(feedId);
                }
                endInsertRows();
                for (const qint64 fid : subFolders) insertSubtree(fid);
            };
        insertSubtree(std::nullopt);
        return;
    }

    // 1. Remove deleted feeds.
    const QList<qint64> existingFeedIds = feeds_.keys();
    for (const qint64 feedId : existingFeedIds) {
        if (targetFeeds.contains(feedId)) continue;
        const std::optional<qint64> curParent = feeds_.value(feedId).feed.folderId;
        const QModelIndex pIdx = parentIndexFor(curParent);
        const int row = rowOfFeed(feedId);
        if (row >= 0) {
            beginRemoveRows(pIdx, row, row);
            childFeedList(curParent).removeAll(feedId);
            feeds_.remove(feedId);
            unreadByFeed_.set(feedId, 0);
            endRemoveRows();
        }
    }

    // 2. Evacuate surviving feeds whose current folder is about to be deleted (e.g. folder delete
    //    cascaded folder_id = NULL on surviving feeds).
    const QModelIndex rootSectionIdx = indexForSection(Section::Folders);
    const QList<qint64> survivingFeedIds = feeds_.keys();
    for (const qint64 feedId : survivingFeedIds) {
        const std::optional<qint64> curParent = feeds_.value(feedId).feed.folderId;
        if (!curParent || targetFolders.contains(*curParent)) continue;
        const QModelIndex oldParentIdx = parentIndexFor(curParent);
        const int oldRow = rowOfFeed(feedId);
        const int dstRow = static_cast<int>(rootFolderIds_.size() + rootFeedIds_.size());
        if (oldRow >= 0 && beginMoveRows(oldParentIdx, oldRow, oldRow, rootSectionIdx, dstRow)) {
            childFeedList(curParent).removeAll(feedId);
            feeds_[feedId].feed.folderId = std::nullopt;
            rootFeedIds_.append(feedId);
            endMoveRows();
        }
    }

    // 3. Evacuate any surviving folder whose current parent is about to be deleted (defensive).
    const QList<qint64> existingFolderIds = folders_.keys();
    for (const qint64 folderId : existingFolderIds) {
        if (!targetFolders.contains(folderId)) continue;
        const std::optional<qint64> curParent = folders_.value(folderId).folder.parentId;
        if (!curParent || targetFolders.contains(*curParent)) continue;
        const QModelIndex oldParentIdx = parentIndexFor(curParent);
        const int oldRow = rowOfFolder(folderId);
        const int dstRow = static_cast<int>(rootFolderIds_.size());
        if (oldRow >= 0 && beginMoveRows(oldParentIdx, oldRow, oldRow, rootSectionIdx, dstRow)) {
            childFolderList(curParent).removeAll(folderId);
            folders_[folderId].folder.parentId = std::nullopt;
            rootFolderIds_.append(folderId);
            endMoveRows();
        }
    }

    // 4. Remove deleted folders bottom-up (deepest first so every removed folder is a leaf).
    QVector<qint64> deletedFolders;
    for (const qint64 folderId : existingFolderIds) {
        if (!targetFolders.contains(folderId)) deletedFolders.append(folderId);
    }
    std::sort(deletedFolders.begin(), deletedFolders.end(),
              [this](qint64 a, qint64 b) { return folderDepth(a) > folderDepth(b); });
    for (const qint64 folderId : deletedFolders) {
        if (!folders_.contains(folderId)) continue;
        const std::optional<qint64> curParent = folders_.value(folderId).folder.parentId;
        const QModelIndex pIdx = parentIndexFor(curParent);
        const int row = rowOfFolder(folderId);
        if (row >= 0) {
            beginRemoveRows(pIdx, row, row);
            childFolderList(curParent).removeAll(folderId);
            folders_.remove(folderId);
            endRemoveRows();
        }
    }

    // 5. Insert new folders top-down so every parent exists before its children.
    QVector<qint64> newFolders;
    for (auto it = targetFolders.constBegin(); it != targetFolders.constEnd(); ++it) {
        if (!folders_.contains(it.key())) newFolders.append(it.key());
    }
    auto targetDepth = [&targetFolders](qint64 fid) {
        int depth = 0;
        std::optional<qint64> cur = fid;
        while (cur && depth <= core::kMaxFolderDepth) {
            ++depth;
            cur = targetFolders.value(*cur).parentId;
        }
        return depth;
    };
    std::sort(newFolders.begin(), newFolders.end(),
              [&](qint64 a, qint64 b) { return targetDepth(a) < targetDepth(b); });
    for (const qint64 folderId : newFolders) {
        const Folder& target = targetFolders.value(folderId);
        const std::optional<qint64> parentId =
            (target.parentId && folders_.contains(*target.parentId)) ? target.parentId
                                                                     : std::nullopt;
        const QModelIndex pIdx = parentIndexFor(parentId);
        const int dstRow = static_cast<int>(childFolderList(parentId).size());
        beginInsertRows(pIdx, dstRow, dstRow);
        FolderNode node;
        node.folder = target;
        node.folder.parentId = parentId;
        folders_.insert(folderId, std::move(node));
        childFolderList(parentId).append(folderId);
        endInsertRows();
    }

    // 6. Reparent existing folders whose parentId changed (multi-pass handles parent/child swaps).
    bool madeProgress = true;
    while (madeProgress) {
        madeProgress = false;
        const QList<qint64> allFolders = folders_.keys();
        for (const qint64 folderId : allFolders) {
            const std::optional<qint64> curParent = folders_.value(folderId).folder.parentId;
            const std::optional<qint64> dstParent = targetFolders.value(folderId).parentId;
            if (curParent == dstParent) continue;
            if (dstParent && (*dstParent == folderId || isDescendantFolder(folderId, *dstParent))) {
                continue;
            }
            const QModelIndex oldPIdx = parentIndexFor(curParent);
            const QModelIndex newPIdx = parentIndexFor(dstParent);
            const int oldRow = rowOfFolder(folderId);
            const int dstRow = static_cast<int>(childFolderList(dstParent).size());
            if (oldRow >= 0 && beginMoveRows(oldPIdx, oldRow, oldRow, newPIdx, dstRow)) {
                childFolderList(curParent).removeAll(folderId);
                folders_[folderId].folder.parentId = dstParent;
                childFolderList(dstParent).append(folderId);
                endMoveRows();
                madeProgress = true;
            }
        }
    }
    // Defensive fallback if an unresolvable structural cycle existed across snapshots.
    for (auto it = folders_.constBegin(); it != folders_.constEnd(); ++it) {
        if (it->folder.parentId != targetFolders.value(it.key()).parentId) {
            rebuildFoldersAndFeedsFromScratch(nextFolders, nextFeeds);
            return;
        }
    }

    // 7. Reparent surviving feeds whose folderId changed.
    const QList<qint64> currentFeeds = feeds_.keys();
    for (const qint64 feedId : currentFeeds) {
        const std::optional<qint64> curParent = feeds_.value(feedId).feed.folderId;
        const std::optional<qint64> dstParent = targetFeeds.value(feedId).folderId;
        if (curParent == dstParent) continue;
        const QModelIndex oldPIdx = parentIndexFor(curParent);
        const QModelIndex newPIdx = parentIndexFor(dstParent);
        const int oldRow = rowOfFeed(feedId);
        const int dstRow = static_cast<int>(childFolderList(dstParent).size()
                                            + childFeedList(dstParent).size());
        if (oldRow >= 0 && beginMoveRows(oldPIdx, oldRow, oldRow, newPIdx, dstRow)) {
            childFeedList(curParent).removeAll(feedId);
            feeds_[feedId].feed.folderId = dstParent;
            childFeedList(dstParent).append(feedId);
            endMoveRows();
        }
    }

    // 8. Insert new feeds into their target parent.
    for (auto it = targetFeeds.constBegin(); it != targetFeeds.constEnd(); ++it) {
        if (feeds_.contains(it.key())) continue;
        const std::optional<qint64> parentId = it->folderId;
        const QModelIndex pIdx = parentIndexFor(parentId);
        const int dstRow = static_cast<int>(childFolderList(parentId).size()
                                            + childFeedList(parentId).size());
        beginInsertRows(pIdx, dstRow, dstRow);
        FeedNode node;
        node.feed = it.value();
        feeds_.insert(it.key(), std::move(node));
        childFeedList(parentId).append(it.key());
        endInsertRows();
    }

    // 9. Reorder sibling folders and sibling feeds under root and every folder (always move UP).
    const auto reorderContainer = [&](std::optional<qint64> parentId,
                                      const QVector<qint64>& wantedFolders,
                                      const QVector<qint64>& wantedFeeds) {
        const QModelIndex pIdx = parentIndexFor(parentId);
        QVector<qint64>& curFolders = childFolderList(parentId);
        for (int t = 0; t < static_cast<int>(wantedFolders.size()); ++t) {
            const qint64 wanted = wantedFolders.at(t);
            const int cur = static_cast<int>(curFolders.indexOf(wanted));
            if (cur <= t) continue;
            if (beginMoveRows(pIdx, cur, cur, pIdx, t)) {
                curFolders.removeAt(cur);
                curFolders.insert(t, wanted);
                endMoveRows();
            }
        }
        const int folderOffset = static_cast<int>(curFolders.size());
        QVector<qint64>& curFeeds = childFeedList(parentId);
        for (int t = 0; t < static_cast<int>(wantedFeeds.size()); ++t) {
            const qint64 wanted = wantedFeeds.at(t);
            const int cur = static_cast<int>(curFeeds.indexOf(wanted));
            if (cur <= t) continue;
            const int srcRow = folderOffset + cur;
            const int dstRow = folderOffset + t;
            if (beginMoveRows(pIdx, srcRow, srcRow, pIdx, dstRow)) {
                curFeeds.removeAt(cur);
                curFeeds.insert(t, wanted);
                endMoveRows();
            }
        }
    };

    reorderContainer(std::nullopt, targetRootFolders, targetRootFeeds);
    for (auto it = folders_.constBegin(); it != folders_.constEnd(); ++it) {
        reorderContainer(it.key(), targetChildFolders.value(it.key()),
                         targetChildFeeds.value(it.key()));
    }

    // 10. Patch changed folder and feed metadata in place.
    for (auto it = folders_.begin(); it != folders_.end(); ++it) {
        const Folder& updated = targetFolders.value(it.key());
        if (it->folder.name != updated.name || it->folder.position != updated.position) {
            it->folder.name = updated.name;
            it->folder.position = updated.position;
            const QModelIndex idx = indexForFolder(it.key());
            if (idx.isValid()) {
                emit dataChanged(idx, idx, {Qt::DisplayRole, Qt::AccessibleTextRole});
            }
        }
    }

    for (auto it = feeds_.begin(); it != feeds_.end(); ++it) {
        const Feed& updated = targetFeeds.value(it.key());
        const Feed& prev = it->feed;
        const bool titleChanged = prev.displayTitle() != updated.displayTitle()
                                  || prev.title != updated.title
                                  || prev.customTitle != updated.customTitle;
        const bool blobChanged = prev.iconBlob != updated.iconBlob;
        const bool urlChanged = prev.url != updated.url;
        const bool iconInvalidated =
            blobChanged || (!it->hasCustomIcon && (titleChanged || urlChanged));
        const bool healthChanged = prev.disabled != updated.disabled
                                   || prev.errorCount != updated.errorCount
                                   || prev.lastError != updated.lastError;
        it->feed = updated;
        if (iconInvalidated) {
            it->iconReady = false;
            it->icon = {};
            it->hasCustomIcon = false;
        }
        if (titleChanged || iconInvalidated || healthChanged || urlChanged) {
            const QModelIndex idx = indexForFeed(it.key());
            if (idx.isValid()) {
                emit dataChanged(idx, idx,
                                 {Qt::DisplayRole, Qt::DecorationRole, Qt::ToolTipRole,
                                  Qt::AccessibleTextRole, ErrorStateRole, ErrorCountRole,
                                  LastErrorRole, FeedUrlRole, HasCustomIconRole});
            }
        }
    }
}

void SidebarModel::rebuildFoldersAndFeedsFromScratch(const QVector<Folder>& nextFolders,
                                                     const QVector<Feed>& nextFeeds) {
    beginResetModel();
    folders_.clear();
    feeds_.clear();
    rootFolderIds_.clear();
    rootFeedIds_.clear();
    endResetModel();
    applyFoldersAndFeedsDiff(nextFolders, nextFeeds);
}

void SidebarModel::applyCounts(const storage::LibraryCounts& counts) {
    assertGuiThread();

    // Diff per-feed unread counts, emit once per changed feed, then bubble exact subtree sums
    // once per changed ancestor folder (05 §2) to avoid intermediate flicker.
    QSet<qint64> affectedFeeds;
    for (auto it = counts.unreadByFeed.constBegin(); it != counts.unreadByFeed.constEnd(); ++it) {
        affectedFeeds.insert(it.key());
    }
    for (auto it = unreadByFeed_.counts().constBegin(); it != unreadByFeed_.counts().constEnd();
         ++it) {
        affectedFeeds.insert(it.key());
    }

    for (const qint64 feedId : affectedFeeds) {
        const int oldCount = unreadByFeed_.count(feedId);
        const int newCount = counts.unreadByFeed.value(feedId, 0);
        if (oldCount == newCount) continue;
        const int delta = newCount - oldCount;
        unreadByFeed_.add(feedId, delta);
        if (feeds_.contains(feedId)) {
            const QModelIndex feedIdx = indexForFeed(feedId);
            if (feedIdx.isValid()) {
                emit dataChanged(feedIdx, feedIdx, {UnreadCountRole, Qt::AccessibleTextRole});
            }
        }
    }

    // Clean up any stale feed IDs (e.g. deleted feeds) from the cache after applying deltas.
    unreadByFeed_.reset(counts.unreadByFeed);

    // Bubble exact subtree totals to ancestor folders (single dataChanged per affected folder).
    recomputeFolderCountsAndEmit();

    // Update Smart Views: All and Unread both reflect total unread count (05 §1, T4.2).
    int nextTotal = 0;
    for (auto it = feeds_.constBegin(); it != feeds_.constEnd(); ++it) {
        nextTotal += unreadByFeed_.count(it.key());
    }
    if (nextTotal != totalUnread_) {
        totalUnread_ = nextTotal;
        const QModelIndex allIdx = indexForSmartView(SmartView::All);
        const QModelIndex unreadIdx = indexForSmartView(SmartView::Unread);
        const QModelIndex foldersIdx = indexForSection(Section::Folders);
        emit dataChanged(allIdx, unreadIdx, {UnreadCountRole, Qt::AccessibleTextRole});
        emit dataChanged(foldersIdx, foldersIdx, {UnreadCountRole});
        emit totalUnreadChanged(totalUnread_);
    }

    if (counts.unreadToday != unreadToday_) {
        unreadToday_ = counts.unreadToday;
        const QModelIndex todayIdx = indexForSmartView(SmartView::Today);
        emit dataChanged(todayIdx, todayIdx, {UnreadCountRole, Qt::AccessibleTextRole});
    }

    if (counts.starred != starredCount_) {
        starredCount_ = counts.starred;
        const QModelIndex starredIdx = indexForSmartView(SmartView::Starred);
        emit dataChanged(starredIdx, starredIdx, {UnreadCountRole, Qt::AccessibleTextRole});
    }

    // Diff per-tag unread counts.
    unreadByTag_ = counts.unreadByTag;
    for (int row = 0; row < static_cast<int>(tagOrder_.size()); ++row) {
        const qint64 tagId = tagOrder_.at(row);
        TagNode& node = tags_[tagId];
        const int nextCount = unreadByTag_.value(tagId, 0);
        if (node.unreadCount != nextCount) {
            node.unreadCount = nextCount;
            const QModelIndex tagIdx = index(row, 0, indexForSection(Section::Tags));
            emit dataChanged(tagIdx, tagIdx, {UnreadCountRole, Qt::AccessibleTextRole});
        }
    }

    emit countsUpdated();
}

int SidebarModel::computeFolderSubtreeUnread(qint64 folderId, QHash<qint64, int>* totals) const {
    const auto cached = totals->constFind(folderId);
    if (cached != totals->constEnd()) return *cached;
    const auto it = folders_.constFind(folderId);
    if (it == folders_.constEnd()) return 0;

    // Insert 0 first to break any hypothetical cycle defensively.
    totals->insert(folderId, 0);
    int sum = 0;
    for (const qint64 feedId : it->childFeedIds) {
        sum += unreadByFeed_.count(feedId);
    }
    for (const qint64 childFolderId : it->childFolderIds) {
        sum += computeFolderSubtreeUnread(childFolderId, totals);
    }
    totals->insert(folderId, sum);
    return sum;
}

void SidebarModel::recomputeFolderCountsAndEmit() {
    QHash<qint64, int> exactTotals;
    exactTotals.reserve(folders_.size());
    for (auto it = folders_.constBegin(); it != folders_.constEnd(); ++it) {
        computeFolderSubtreeUnread(it.key(), &exactTotals);
    }
    for (auto it = folders_.begin(); it != folders_.end(); ++it) {
        const int exact = exactTotals.value(it.key(), 0);
        if (it->unreadCount != exact) {
            it->unreadCount = exact;
            const QModelIndex idx = indexForFolder(it.key());
            if (idx.isValid()) {
                emit dataChanged(idx, idx, {UnreadCountRole, Qt::AccessibleTextRole});
            }
        }
    }
}

// ---- QAbstractItemModel implementation ----

QModelIndex SidebarModel::index(int row, int column, const QModelIndex& parent) const {
    if (column != 0 || row < 0) return {};

    if (!parent.isValid()) {
        if (row >= static_cast<int>(Section::Count)) return {};
        return createIndex(row, 0, encodeId(NodeKind::Section, row));
    }

    if (parent.column() != 0) return {};

    const NodeKind parentKind = decodeKind(parent.internalId());
    const qint64 parentPayload = decodePayload(parent.internalId());

    switch (parentKind) {
    case NodeKind::Section: {
        switch (static_cast<Section>(parentPayload)) {
        case Section::SmartViews:
            if (row >= static_cast<int>(SmartView::Count)) return {};
            return createIndex(row, 0, encodeId(NodeKind::SmartView, row));
        case Section::SavedSearches:
            if (row >= static_cast<int>(savedSearchOrder_.size())) return {};
            return createIndex(row, 0, encodeId(NodeKind::SavedSearch, savedSearchOrder_.at(row)));
        case Section::Folders: {
            const int folderCount = static_cast<int>(rootFolderIds_.size());
            if (row < folderCount) {
                return createIndex(row, 0, encodeId(NodeKind::Folder, rootFolderIds_.at(row)));
            }
            const int feedIndex = row - folderCount;
            if (feedIndex >= static_cast<int>(rootFeedIds_.size())) return {};
            return createIndex(row, 0, encodeId(NodeKind::Feed, rootFeedIds_.at(feedIndex)));
        }
        case Section::Tags:
            if (row >= static_cast<int>(tagOrder_.size())) return {};
            return createIndex(row, 0, encodeId(NodeKind::Tag, tagOrder_.at(row)));
        case Section::Count:
            return {};
        }
        return {};
    }
    case NodeKind::Folder: {
        const auto it = folders_.constFind(parentPayload);
        if (it == folders_.constEnd()) return {};
        const int folderCount = static_cast<int>(it->childFolderIds.size());
        if (row < folderCount) {
            return createIndex(row, 0, encodeId(NodeKind::Folder, it->childFolderIds.at(row)));
        }
        const int feedIndex = row - folderCount;
        if (feedIndex >= static_cast<int>(it->childFeedIds.size())) return {};
        return createIndex(row, 0, encodeId(NodeKind::Feed, it->childFeedIds.at(feedIndex)));
    }
    case NodeKind::SmartView:
    case NodeKind::SavedSearch:
    case NodeKind::Feed:
    case NodeKind::Tag:
        return {};
    }
    return {};
}

QModelIndex SidebarModel::parent(const QModelIndex& child) const {
    if (!child.isValid() || child.column() != 0) return {};

    const NodeKind kind = decodeKind(child.internalId());
    const qint64 payload = decodePayload(child.internalId());

    switch (kind) {
    case NodeKind::Section:
        return {};
    case NodeKind::SmartView:
        return indexForSection(Section::SmartViews);
    case NodeKind::SavedSearch:
        return indexForSection(Section::SavedSearches);
    case NodeKind::Tag:
        return indexForSection(Section::Tags);
    case NodeKind::Folder: {
        const auto it = folders_.constFind(payload);
        if (it == folders_.constEnd()) return {};
        return parentIndexFor(it->folder.parentId);
    }
    case NodeKind::Feed: {
        const auto it = feeds_.constFind(payload);
        if (it == feeds_.constEnd()) return {};
        return parentIndexFor(it->feed.folderId);
    }
    }
    return {};
}

int SidebarModel::rowCount(const QModelIndex& parent) const {
    if (!parent.isValid()) return static_cast<int>(Section::Count);
    if (parent.column() != 0) return 0;

    const NodeKind kind = decodeKind(parent.internalId());
    const qint64 payload = decodePayload(parent.internalId());

    switch (kind) {
    case NodeKind::Section:
        switch (static_cast<Section>(payload)) {
        case Section::SmartViews:
            return static_cast<int>(SmartView::Count);
        case Section::SavedSearches:
            return static_cast<int>(savedSearchOrder_.size());
        case Section::Folders:
            return static_cast<int>(rootFolderIds_.size() + rootFeedIds_.size());
        case Section::Tags:
            return static_cast<int>(tagOrder_.size());
        case Section::Count:
            return 0;
        }
        return 0;
    case NodeKind::Folder: {
        const auto it = folders_.constFind(payload);
        if (it == folders_.constEnd()) return 0;
        return static_cast<int>(it->childFolderIds.size() + it->childFeedIds.size());
    }
    case NodeKind::SmartView:
    case NodeKind::SavedSearch:
    case NodeKind::Feed:
    case NodeKind::Tag:
        return 0;
    }
    return 0;
}

int SidebarModel::columnCount(const QModelIndex& parent) const {
    if (parent.isValid() && parent.column() != 0) return 0;
    return 1;
}

bool SidebarModel::hasChildren(const QModelIndex& parent) const {
    return rowCount(parent) > 0;
}

QVariant SidebarModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (section == 0 && orientation == Qt::Horizontal && role == Qt::DisplayRole) {
        return tr("Library");
    }
    return {};
}

QVariant SidebarModel::data(const QModelIndex& index, int role) const {
    if (!checkIndex(index, CheckIndexOption::IndexIsValid)) return {};
    if (index.column() != 0) return {};

    const NodeKind kind = decodeKind(index.internalId());
    const qint64 payload = decodePayload(index.internalId());

    if (role == NodeKindRole) return static_cast<int>(kind);
    if (role == EntityIdRole) return payload;

    switch (kind) {
    case NodeKind::Section: {
        const auto section = static_cast<Section>(payload);
        switch (role) {
        case Qt::DisplayRole:
        case Qt::AccessibleTextRole:
            return sectionTitle(section);
        case SectionRole:
            return static_cast<int>(section);
        case SmartViewRole:
            return -1;
        case UnreadCountRole:
            return section == Section::Folders ? totalUnread_ : 0;
        default:
            return {};
        }
    }
    case NodeKind::SmartView: {
        const auto view = static_cast<SmartView>(payload);
        int count = 0;
        switch (view) {
        case SmartView::All:
        case SmartView::Unread:
            count = totalUnread_;
            break;
        case SmartView::Today:
            count = unreadToday_;
            break;
        case SmartView::Starred:
            count = starredCount_;
            break;
        case SmartView::Briefing:
        case SmartView::Dashboard:
        case SmartView::Count:
            count = 0;
            break;
        }
        switch (role) {
        case Qt::DisplayRole:
            return smartViewTitle(view);
        case Qt::AccessibleTextRole: {
            const QString label = smartViewTitle(view);
            if (view == SmartView::Starred) {
                return tr("%1, %2 starred").arg(label).arg(count);
            }
            if (view == SmartView::Briefing || view == SmartView::Dashboard) {
                return label;
            }
            return tr("%1, %2 unread").arg(label).arg(count);
        }
        case SectionRole:
            return static_cast<int>(Section::SmartViews);
        case SmartViewRole:
            return static_cast<int>(view);
        case UnreadCountRole:
            return count;
        default:
            return {};
        }
    }
    case NodeKind::SavedSearch: {
        const auto it = savedSearches_.constFind(payload);
        if (it == savedSearches_.constEnd()) return {};
        const storage::SavedSearch& s = it->search;
        switch (role) {
        case Qt::DisplayRole:
            return s.name;
        case Qt::ToolTipRole:
            return s.query;
        case Qt::AccessibleTextRole:
            return tr("%1, saved search").arg(s.name);
        case SectionRole:
            return static_cast<int>(Section::SavedSearches);
        case SmartViewRole:
            return -1;
        case UnreadCountRole:
            return 0;
        case SavedSearchQueryRole:
            return s.query;
        case SavedSearchNotifyRole:
            return s.notify;
        default:
            return {};
        }
    }
    case NodeKind::Folder: {
        const auto it = folders_.constFind(payload);
        if (it == folders_.constEnd()) return {};
        switch (role) {
        case Qt::DisplayRole:
            return it->folder.name;
        case Qt::AccessibleTextRole:
            return tr("%1 folder, %2 unread").arg(it->folder.name).arg(it->unreadCount);
        case SectionRole:
            return static_cast<int>(Section::Folders);
        case SmartViewRole:
            return -1;
        case UnreadCountRole:
            return it->unreadCount;
        default:
            return {};
        }
    }
    case NodeKind::Feed: {
        const auto it = feeds_.constFind(payload);
        if (it == feeds_.constEnd()) return {};
        const Feed& feed = it->feed;
        const int unread = unreadByFeed_.count(feed.id);
        const ErrorState errState = errorStateFor(feed);
        switch (role) {
        case Qt::DisplayRole:
            return feed.displayTitle();
        case Qt::DecorationRole:
            ensureFeedIcon(*it);
            return it->icon;
        case Qt::ToolTipRole: {
            if (errState == ErrorState::Disabled) {
                return feed.lastError.isEmpty()
                           ? tr("%1 — Feed disabled").arg(feed.displayTitle())
                           : tr("%1 — Feed disabled: %2").arg(feed.displayTitle(), feed.lastError);
            }
            if (errState == ErrorState::Warning) {
                return feed.lastError.isEmpty()
                           ? tr("%1 — %2 consecutive fetch errors")
                                 .arg(feed.displayTitle())
                                 .arg(feed.errorCount)
                           : tr("%1 — %2 fetch errors: %3")
                                 .arg(feed.displayTitle())
                                 .arg(feed.errorCount)
                                 .arg(feed.lastError);
            }
            return feed.url;
        }
        case Qt::AccessibleTextRole: {
            QString text = tr("%1, %2 unread").arg(feed.displayTitle()).arg(unread);
            if (errState == ErrorState::Disabled) text += tr(", disabled");
            else if (errState == ErrorState::Warning) text += tr(", fetch errors");
            return text;
        }
        case SectionRole:
            return static_cast<int>(Section::Folders);
        case SmartViewRole:
            return -1;
        case UnreadCountRole:
            return unread;
        case ErrorStateRole:
            return static_cast<int>(errState);
        case ErrorCountRole:
            return feed.errorCount;
        case LastErrorRole:
            return feed.lastError;
        case FeedUrlRole:
            return feed.url;
        case HasCustomIconRole:
            ensureFeedIcon(*it);
            return it->hasCustomIcon;
        default:
            return {};
        }
    }
    case NodeKind::Tag: {
        const auto it = tags_.constFind(payload);
        if (it == tags_.constEnd()) return {};
        switch (role) {
        case Qt::DisplayRole:
            return it->tag.name;
        case Qt::DecorationRole:
            ensureTagDotIcon(*it);
            return it->dotIcon;
        case Qt::AccessibleTextRole:
            return tr("%1 tag, %2 unread").arg(it->tag.name).arg(it->unreadCount);
        case SectionRole:
            return static_cast<int>(Section::Tags);
        case SmartViewRole:
            return -1;
        case UnreadCountRole:
            return it->unreadCount;
        case TagColorRole:
            return it->color;
        case TagColorHexRole:
            return it->tag.color;
        default:
            return {};
        }
    }
    }
    return {};
}

Qt::ItemFlags SidebarModel::flags(const QModelIndex& index) const {
    if (!index.isValid()) return Qt::NoItemFlags;

    const NodeKind kind = decodeKind(index.internalId());
    const qint64 payload = decodePayload(index.internalId());

    switch (kind) {
    case NodeKind::Section: {
        Qt::ItemFlags f = Qt::ItemIsEnabled;
        if (dragDropEnabled_
            && (static_cast<Section>(payload) == Section::Folders
                || static_cast<Section>(payload) == Section::SavedSearches)) {
            f |= Qt::ItemIsDropEnabled;
        }
        return f;
    }
    case NodeKind::SmartView:
        return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemNeverHasChildren;
    case NodeKind::SavedSearch: {
        Qt::ItemFlags f = Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemNeverHasChildren;
        if (dragDropEnabled_) f |= Qt::ItemIsDragEnabled;
        return f;
    }
    case NodeKind::Folder: {
        Qt::ItemFlags f = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (dragDropEnabled_) f |= Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled;
        return f;
    }
    case NodeKind::Feed: {
        Qt::ItemFlags f = Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemNeverHasChildren;
        if (dragDropEnabled_) f |= Qt::ItemIsDragEnabled;
        return f;
    }
    case NodeKind::Tag: {
        Qt::ItemFlags f = Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemNeverHasChildren;
        if (dragDropEnabled_) f |= Qt::ItemIsDropEnabled;
        return f;
    }
    }
    return Qt::NoItemFlags;
}

// ---- Drag and drop ----

Qt::DropActions SidebarModel::supportedDragActions() const {
    return dragDropEnabled_ ? Qt::MoveAction : Qt::IgnoreAction;
}

Qt::DropActions SidebarModel::supportedDropActions() const {
    return dragDropEnabled_ ? (Qt::MoveAction | Qt::CopyAction) : Qt::IgnoreAction;
}

QStringList SidebarModel::mimeTypes() const {
    return {folderMimeType(), feedMimeType(), savedSearchMimeType(), articleIdsMimeType()};
}

QMimeData* SidebarModel::mimeData(const QModelIndexList& indexes) const {
    if (!dragDropEnabled_) return nullptr;
    for (const QModelIndex& idx : indexes) {
        if (!idx.isValid() || idx.column() != 0) continue;
        const NodeKind kind = decodeKind(idx.internalId());
        const qint64 id = decodePayload(idx.internalId());
        if (kind == NodeKind::Folder) {
            auto* data = new QMimeData;
            data->setData(folderMimeType(), QByteArray::number(id));
            return data;
        }
        if (kind == NodeKind::Feed) {
            auto* data = new QMimeData;
            data->setData(feedMimeType(), QByteArray::number(id));
            return data;
        }
        if (kind == NodeKind::SavedSearch) {
            auto* data = new QMimeData;
            data->setData(savedSearchMimeType(), QByteArray::number(id));
            return data;
        }
    }
    return nullptr;
}

SidebarModel::MoveValidation SidebarModel::validateFolderMove(
    qint64 folderId, std::optional<qint64> targetParentId) const {
    if (!folders_.contains(folderId)) {
        return {false, tr("That folder no longer exists.")};
    }
    if (targetParentId.has_value()) {
        if (!folders_.contains(*targetParentId)) {
            return {false, tr("The destination folder no longer exists.")};
        }
        if (*targetParentId == folderId || isDescendantFolder(folderId, *targetParentId)) {
            return {false, tr("A folder cannot be moved into itself or one of its subfolders.")};
        }
    }
    const int parentDepth = folderDepth(targetParentId);
    const int subtreeHeight = folderSubtreeHeight(folderId);
    if (parentDepth + subtreeHeight > core::kMaxFolderDepth) {
        return {false, tr("Folders can be nested %1 levels deep at most.")
                           .arg(core::kMaxFolderDepth)};
    }
    const Folder& moving = folders_.value(folderId).folder;
    if (moving.parentId != targetParentId) {
        for (const qint64 siblingId : childFolderList(targetParentId)) {
            if (siblingId == folderId) continue;
            if (folders_.value(siblingId).folder.name.compare(moving.name, Qt::CaseInsensitive)
                == 0) {
                return {false,
                        tr("There is already a folder named \"%1\" here.").arg(moving.name)};
            }
        }
    }
    return {true, {}};
}

SidebarModel::MoveValidation SidebarModel::validateDrop(const QMimeData* data, int row, int column,
                                                        const QModelIndex& parent) const {
    if (!dragDropEnabled_ || data == nullptr
        || !checkIndex(parent, CheckIndexOption::IndexIsValid) || parent.column() != 0
        || row < -1 || column < -1 || column > 0) {
        return {false, {}};
    }

    const NodeKind parentKind = decodeKind(parent.internalId());
    const qint64 parentPayload = decodePayload(parent.internalId());

    // Dropping article rows onto a Tag row (T5.2 #5).
    if (data->hasFormat(articleIdsMimeType())) {
        if (parentKind != NodeKind::Tag || row != -1) return {false, {}};
        const QVector<qint64> ids = parseArticleIdsMime(data->data(articleIdsMimeType()));
        if (ids.isEmpty() || !tags_.contains(parentPayload)) return {false, {}};
        return {true, {}};
    }

    // Reordering saved searches under Section::SavedSearches.
    if (data->hasFormat(savedSearchMimeType())) {
        if (parentKind != NodeKind::Section
            || static_cast<Section>(parentPayload) != Section::SavedSearches) {
            return {false, {}};
        }
        qint64 searchId = 0;
        if (!parseSingleId(data->data(savedSearchMimeType()), &searchId)
            || !savedSearches_.contains(searchId)) {
            return {false, {}};
        }
        return {true, {}};
    }

    // Folders and feeds drop only into Section::Folders (root) or a Folder row.
    std::optional<qint64> targetFolderId;
    if (parentKind == NodeKind::Section
        && static_cast<Section>(parentPayload) == Section::Folders) {
        targetFolderId = std::nullopt;
    } else if (parentKind == NodeKind::Folder && folders_.contains(parentPayload)) {
        targetFolderId = parentPayload;
    } else {
        return {false, {}};
    }

    if (data->hasFormat(folderMimeType())) {
        qint64 folderId = 0;
        if (!parseSingleId(data->data(folderMimeType()), &folderId)) return {false, {}};
        return validateFolderMove(folderId, targetFolderId);
    }

    if (data->hasFormat(feedMimeType())) {
        qint64 feedId = 0;
        if (!parseSingleId(data->data(feedMimeType()), &feedId) || !feeds_.contains(feedId)) {
            return {false, {}};
        }
        return {true, {}};
    }

    return {false, {}};
}

bool SidebarModel::canDropMimeData(const QMimeData* data, Qt::DropAction action, int row,
                                   int column, const QModelIndex& parent) const {
    if (action != Qt::MoveAction && action != Qt::CopyAction) return false;
    return validateDrop(data, row, column, parent).valid;
}

// Note: removeRows() is intentionally not overridden so Qt's internal MoveAction cleanup does not
// strip rows before the async StorageEngine transaction commits and notifies via feedsChanged().
bool SidebarModel::dropMimeData(const QMimeData* data, Qt::DropAction action, int row, int column,
                                const QModelIndex& parent) {
    assertGuiThread();
    if (action == Qt::IgnoreAction) return true;
    if (action != Qt::MoveAction && action != Qt::CopyAction) return false;

    const MoveValidation check = validateDrop(data, row, column, parent);
    if (!check.valid) {
        if (!check.reason.isEmpty()) emit dropRejected(check.reason);
        return false;
    }

    const NodeKind parentKind = decodeKind(parent.internalId());
    const qint64 parentPayload = decodePayload(parent.internalId());

    // 1. Articles dropped onto a Tag row (T5.2 #5).
    if (data->hasFormat(articleIdsMimeType())) {
        const QVector<qint64> ids = parseArticleIdsMime(data->data(articleIdsMimeType()));
        if (ids.isEmpty()) return false;
        applyTagToArticles(ids, parentPayload);
        return true;
    }

    // 2. Saved search reorder.
    if (data->hasFormat(savedSearchMimeType())) {
        qint64 searchId = 0;
        if (!parseSingleId(data->data(savedSearchMimeType()), &searchId)) return false;
        const int sourceIdx = static_cast<int>(savedSearchOrder_.indexOf(searchId));
        int targetIdx = row < 0 ? static_cast<int>(savedSearchOrder_.size()) : row;
        if (sourceIdx >= 0 && sourceIdx < targetIdx) --targetIdx;
        reorderSavedSearch(searchId, targetIdx)
            .then(this, [this](QFuture<services::LibraryResult> future) {
                const auto res = futureResult(future);
                if (res && !res->ok()) emit dropRejected(res->error);
            });
        return true;
    }

    const std::optional<qint64> targetFolderId =
        parentKind == NodeKind::Folder ? std::optional<qint64>(parentPayload) : std::nullopt;

    // 3. Folder reorder or reparent (T5.1 #2).
    if (data->hasFormat(folderMimeType())) {
        qint64 folderId = 0;
        if (!parseSingleId(data->data(folderMimeType()), &folderId)) return false;
        const Folder& moving = folders_.value(folderId).folder;
        const QVector<qint64>& targetSiblings = childFolderList(targetFolderId);
        int targetIdx = -1;
        if (row >= 0) {
            targetIdx = std::min(row, static_cast<int>(targetSiblings.size()));
            if (moving.parentId == targetFolderId) {
                const int sourceIdx = static_cast<int>(targetSiblings.indexOf(folderId));
                if (sourceIdx >= 0 && sourceIdx < targetIdx) --targetIdx;
            }
        }
        moveFolder(folderId, targetFolderId, targetIdx)
            .then(this, [this](QFuture<services::LibraryResult> future) {
                const auto res = futureResult(future);
                if (res && !res->ok()) emit dropRejected(res->error);
            });
        return true;
    }

    // 4. Feed move / reorder (T5.1 #2).
    if (data->hasFormat(feedMimeType())) {
        qint64 feedId = 0;
        if (!parseSingleId(data->data(feedMimeType()), &feedId)) return false;
        const Feed& moving = feeds_.value(feedId).feed;
        const int folderOffset = static_cast<int>(childFolderList(targetFolderId).size());
        const QVector<qint64>& targetSiblings = childFeedList(targetFolderId);
        int targetIdx = -1;
        if (row >= 0) {
            targetIdx =
                std::clamp(row - folderOffset, 0, static_cast<int>(targetSiblings.size()));
            if (moving.folderId == targetFolderId) {
                const int sourceIdx = static_cast<int>(targetSiblings.indexOf(feedId));
                if (sourceIdx >= 0 && sourceIdx < targetIdx) --targetIdx;
            }
        }
        moveFeed(feedId, targetFolderId, targetIdx)
            .then(this, [this](QFuture<services::LibraryResult> future) {
                const auto res = futureResult(future);
                if (res && !res->ok()) emit dropRejected(res->error);
            });
        return true;
    }

    return false;
}

void SidebarModel::applyTagToArticles(const QVector<qint64>& articleIds, qint64 tagId) {
    if (articleIds.isEmpty() || !tags_.contains(tagId)) return;
    if (articleActions_ != nullptr) {
        articleActions_->addTag(articleIds, tagId);
        emit articlesTagged(articleIds, tagId);
        return;
    }

    // Fallback when constructed without ArticleActions (e.g. unit tests).
    engine_
        .submit(StoragePriority::Interactive,
                [articleIds, tagId](StorageContext& context) -> QString {
                    storage::Transaction tx(context.db, "sidebar drop tag");
                    if (auto failure = tx.failure()) return failure->message;
                    storage::TagRepository repo(context.db);
                    for (const qint64 id : articleIds) {
                        if (auto failure = repo.attach(id, tagId)) return failure->message;
                    }
                    if (auto failure = tx.commit()) return failure->message;
                    context.deltas.updated(articleIds);
                    context.deltas.feedsChanged();
                    return {};
                })
        .then(this, [this, articleIds, tagId](QFuture<QString> future) {
            const auto err = futureResult(future);
            if (!err) return;
            if (!err->isEmpty()) emit dropRejected(*err);
            else emit articlesTagged(articleIds, tagId);
        });
}

// ---- Folder, feed & saved-search writes ----

QFuture<services::LibraryResult> SidebarModel::moveFolder(qint64 folderId,
                                                          std::optional<qint64> targetParentId,
                                                          int targetIndex) {
    assertGuiThread();
    // Pre-write cycle, depth, and duplicate-name check before touching SQLite (T5.1 #2).
    const MoveValidation check = validateFolderMove(folderId, targetParentId);
    if (!check.valid) {
        return core::makeReadyFuture(services::LibraryResult{check.reason, 0, false});
    }

    return engine_.submit(
        StoragePriority::Interactive,
        [folderId, targetParentId, targetIndex](StorageContext& context) {
            services::LibraryResult result;
            storage::Transaction tx(context.db, "sidebar move folder");
            if (auto failure = tx.failure()) {
                result.error = failure->message;
                return result;
            }
            storage::FolderRepository foldersRepo(context.db);
            QVector<Folder> all;
            if (auto failure = foldersRepo.list(&all)) {
                result.error = failure->message;
                return result;
            }
            std::optional<qint64> oldParentId;
            QString movingName;
            bool found = false;
            for (const Folder& f : std::as_const(all)) {
                if (f.id == folderId) {
                    oldParentId = f.parentId;
                    movingName = f.name;
                    found = true;
                    break;
                }
            }
            if (!found) {
                result.error = placeErrorMessage(storage::PlaceResult::NotFound);
                return result;
            }
            if (oldParentId != targetParentId) {
                for (const Folder& f : std::as_const(all)) {
                    if (f.id != folderId && f.parentId == targetParentId
                        && f.name.compare(movingName, Qt::CaseInsensitive) == 0) {
                        result.error =
                            tr("There is already a folder named \"%1\" here.").arg(movingName);
                        return result;
                    }
                }
            }
            storage::PlaceResult placed{};
            if (auto failure = storage::LibraryRepository(context.db)
                                   .placeFolder(folderId, targetParentId, targetIndex, &placed)) {
                result.error = failure->message;
                return result;
            }
            if (placed != storage::PlaceResult::Placed) {
                result.error = placeErrorMessage(placed);
                return result;
            }
            // Also resequence remaining siblings in the vacated parent so positions stay 0..n-1.
            if (oldParentId != targetParentId) {
                int pos = 0;
                for (const Folder& f : std::as_const(all)) {
                    if (f.id == folderId || f.parentId != oldParentId) continue;
                    if (f.position != pos) {
                        if (auto failure = foldersRepo.move(f.id, oldParentId, pos)) {
                            result.error = failure->message;
                            return result;
                        }
                    }
                    ++pos;
                }
            }
            if (auto failure = tx.commit()) {
                result.error = failure->message;
                return result;
            }
            result.id = folderId;
            context.deltas.feedsChanged();
            return result;
        });
}

QFuture<services::LibraryResult> SidebarModel::moveFeed(qint64 feedId,
                                                        std::optional<qint64> targetFolderId,
                                                        int targetIndex) {
    assertGuiThread();
    return engine_.submit(
        StoragePriority::Interactive,
        [feedId, targetFolderId, targetIndex](StorageContext& context) {
            services::LibraryResult result;
            storage::Transaction tx(context.db, "sidebar move feed");
            if (auto failure = tx.failure()) {
                result.error = failure->message;
                return result;
            }
            storage::FeedRepository feedsRepo(context.db);
            Feed moving;
            bool found = false;
            if (auto failure = feedsRepo.get(feedId, &moving, &found)) {
                result.error = failure->message;
                return result;
            }
            if (!found) {
                result.error = placeErrorMessage(storage::PlaceResult::NotFound);
                return result;
            }
            const std::optional<qint64> oldFolderId = moving.folderId;
            storage::LibraryRepository libRepo(context.db);
            storage::PlaceResult placed{};
            if (auto failure = libRepo.placeFeed(feedId, targetFolderId, targetIndex, &placed)) {
                result.error = failure->message;
                return result;
            }
            if (placed != storage::PlaceResult::Placed) {
                result.error = placeErrorMessage(placed);
                return result;
            }
            // Resequence remaining feeds in the vacated folder to stay contiguous 0..n-1.
            if (oldFolderId != targetFolderId) {
                QVector<Feed> allFeeds;
                if (auto failure = feedsRepo.list(&allFeeds)) {
                    result.error = failure->message;
                    return result;
                }
                QVector<Feed> oldSiblings;
                for (const Feed& f : std::as_const(allFeeds)) {
                    if (f.id != feedId && f.folderId == oldFolderId) oldSiblings.append(f);
                }
                if (!oldSiblings.isEmpty()) {
                    std::sort(oldSiblings.begin(), oldSiblings.end(),
                              [](const Feed& a, const Feed& b) {
                                  if (a.position != b.position) return a.position < b.position;
                                  const int cmp = a.displayTitle().compare(b.displayTitle(),
                                                                           Qt::CaseInsensitive);
                                  return cmp != 0 ? cmp < 0 : a.id < b.id;
                              });
                    storage::PlaceResult ignored{};
                    if (auto failure =
                            libRepo.placeFeed(oldSiblings.first().id, oldFolderId, 0, &ignored)) {
                        result.error = failure->message;
                        return result;
                    }
                }
            }
            if (auto failure = tx.commit()) {
                result.error = failure->message;
                return result;
            }
            result.id = feedId;
            context.deltas.feedsChanged();
            return result;
        });
}

QFuture<int> SidebarModel::feedRuleCount(qint64 feedId) {
    return engine_.submit(StoragePriority::Interactive, [feedId](StorageContext& context) {
        int count = 0;
        if (storage::RuleRepository(context.db).countForFeed(feedId, &count)) return 0;
        return count;
    });
}

// ---- Saved Search writes ----

QFuture<services::LibraryResult> SidebarModel::updateSavedSearch(
    const storage::SavedSearch& search) {
    const QString cleanName = search.name.simplified();
    const QString cleanQuery = search.query.trimmed();
    if (cleanName.isEmpty()) {
        return core::makeReadyFuture(
            services::LibraryResult{tr("Enter a name for the saved search."), 0, false});
    }
    if (cleanQuery.isEmpty()) {
        return core::makeReadyFuture(
            services::LibraryResult{tr("Enter a search query."), 0, false});
    }
    storage::SavedSearch updated = search;
    updated.name = cleanName;
    updated.query = cleanQuery;
    return engine_.submit(
        StoragePriority::Interactive, [updated](StorageContext& context) {
            services::LibraryResult result;
            storage::Transaction tx(context.db, "saved search update");
            if (auto failure = tx.failure()) {
                result.error = failure->message;
                return result;
            }
            if (auto failure = storage::SavedSearchRepository(context.db).update(updated)) {
                result.error = failure->message;
                return result;
            }
            if (auto failure = tx.commit()) {
                result.error = failure->message;
                return result;
            }
            result.id = updated.id;
            context.deltas.feedsChanged();
            return result;
        });
}

QFuture<services::LibraryResult> SidebarModel::reorderSavedSearch(qint64 id, int targetIndex) {
    return engine_.submit(
        StoragePriority::Interactive, [id, targetIndex](StorageContext& context) {
            services::LibraryResult result;
            storage::Transaction tx(context.db, "saved search reorder");
            if (auto failure = tx.failure()) {
                result.error = failure->message;
                return result;
            }
            storage::SavedSearchRepository repo(context.db);
            QVector<storage::SavedSearch> all;
            if (auto failure = repo.list(&all)) {
                result.error = failure->message;
                return result;
            }
            QVector<qint64> ids;
            ids.reserve(all.size());
            for (const auto& s : all) ids.append(s.id);
            if (!ids.contains(id)) {
                result.error = tr("That saved search no longer exists.");
                return result;
            }
            ids.removeAll(id);
            const int pos = targetIndex < 0 || targetIndex > static_cast<int>(ids.size())
                                ? static_cast<int>(ids.size())
                                : targetIndex;
            ids.insert(pos, id);
            for (int i = 0; i < static_cast<int>(ids.size()); ++i) {
                if (auto failure = repo.reorder(ids.at(i), i)) {
                    result.error = failure->message;
                    return result;
                }
            }
            if (auto failure = tx.commit()) {
                result.error = failure->message;
                return result;
            }
            result.id = id;
            context.deltas.feedsChanged();
            return result;
        });
}

// ---- Selection & scope mapping ----

std::optional<Scope> SidebarModel::scopeForIndex(const QModelIndex& index) const {
    if (!index.isValid() || index.column() != 0) return std::nullopt;

    const NodeKind kind = decodeKind(index.internalId());
    const qint64 payload = decodePayload(index.internalId());

    switch (kind) {
    case NodeKind::Section:
        return std::nullopt;
    case NodeKind::SmartView:
        switch (static_cast<SmartView>(payload)) {
        case SmartView::All:
            return Scope::all();
        case SmartView::Unread:
            return Scope::unread();
        case SmartView::Today:
            return Scope::today();
        case SmartView::Starred:
            return Scope::starred();
        case SmartView::Briefing:
            return Scope::digest();
        case SmartView::Dashboard:
        case SmartView::Count:
            return std::nullopt;
        }
        return std::nullopt;
    case NodeKind::SavedSearch: {
        const auto it = savedSearches_.constFind(payload);
        if (it == savedSearches_.constEnd()) return std::nullopt;
        return Scope::search(it->search.query);
    }
    case NodeKind::Folder:
        if (!folders_.contains(payload)) return std::nullopt;
        return Scope::folder(payload, /*includeSubfolders=*/true);
    case NodeKind::Feed:
        if (!feeds_.contains(payload)) return std::nullopt;
        return Scope::feed(payload);
    case NodeKind::Tag:
        if (!tags_.contains(payload)) return std::nullopt;
        return Scope::tag(payload);
    }
    return std::nullopt;
}

bool SidebarModel::isSpecialView(const QModelIndex& index) const {
    if (!index.isValid() || decodeKind(index.internalId()) != NodeKind::SmartView) return false;
    const auto view = static_cast<SmartView>(decodePayload(index.internalId()));
    return view == SmartView::Briefing || view == SmartView::Dashboard;
}

void SidebarModel::selectIndex(const QModelIndex& index) {
    assertGuiThread();
    if (!index.isValid() || index.column() != 0) return;

    const NodeKind kind = decodeKind(index.internalId());
    const qint64 payload = decodePayload(index.internalId());

    if (kind == NodeKind::SmartView) {
        const auto view = static_cast<SmartView>(payload);
        if (view == SmartView::Briefing || view == SmartView::Dashboard) {
            emit specialViewSelected(view);
        }
    }
    if (kind == NodeKind::SavedSearch) {
        const auto it = savedSearches_.constFind(payload);
        if (it != savedSearches_.constEnd()) {
            emit savedSearchSelected(it->search);
        }
    }
    if (const auto scope = scopeForIndex(index)) {
        emit scopeSelected(*scope);
    }
}

// ---- Lookups & hierarchy helpers ----

QModelIndex SidebarModel::indexForSection(Section section) const {
    const int row = static_cast<int>(section);
    if (row < 0 || row >= static_cast<int>(Section::Count)) return {};
    return createIndex(row, 0, encodeId(NodeKind::Section, row));
}

QModelIndex SidebarModel::indexForSmartView(SmartView view) const {
    const int row = static_cast<int>(view);
    if (row < 0 || row >= static_cast<int>(SmartView::Count)) return {};
    return createIndex(row, 0, encodeId(NodeKind::SmartView, row));
}

QModelIndex SidebarModel::indexForFolder(qint64 folderId) const {
    const int row = rowOfFolder(folderId);
    if (row < 0) return {};
    return createIndex(row, 0, encodeId(NodeKind::Folder, folderId));
}

QModelIndex SidebarModel::indexForFeed(qint64 feedId) const {
    const int row = rowOfFeed(feedId);
    if (row < 0) return {};
    return createIndex(row, 0, encodeId(NodeKind::Feed, feedId));
}

QModelIndex SidebarModel::indexForTag(qint64 tagId) const {
    const int row = static_cast<int>(tagOrder_.indexOf(tagId));
    if (row < 0) return {};
    return createIndex(row, 0, encodeId(NodeKind::Tag, tagId));
}

QModelIndex SidebarModel::indexForSavedSearch(qint64 savedSearchId) const {
    const int row = static_cast<int>(savedSearchOrder_.indexOf(savedSearchId));
    if (row < 0) return {};
    return createIndex(row, 0, encodeId(NodeKind::SavedSearch, savedSearchId));
}

const Feed* SidebarModel::feedById(qint64 feedId) const {
    const auto it = feeds_.constFind(feedId);
    return it == feeds_.constEnd() ? nullptr : &it->feed;
}

const Folder* SidebarModel::folderById(qint64 folderId) const {
    const auto it = folders_.constFind(folderId);
    return it == folders_.constEnd() ? nullptr : &it->folder;
}

const Tag* SidebarModel::tagById(qint64 tagId) const {
    const auto it = tags_.constFind(tagId);
    return it == tags_.constEnd() ? nullptr : &it->tag;
}

const storage::SavedSearch* SidebarModel::savedSearchById(qint64 savedSearchId) const {
    const auto it = savedSearches_.constFind(savedSearchId);
    return it == savedSearches_.constEnd() ? nullptr : &it->search;
}

int SidebarModel::unreadForFolder(qint64 folderId) const {
    const auto it = folders_.constFind(folderId);
    return it == folders_.constEnd() ? 0 : it->unreadCount;
}

bool SidebarModel::isDescendantFolder(qint64 ancestorFolderId, qint64 candidateFolderId) const {
    std::optional<qint64> cur = candidateFolderId;
    int guard = 0;
    while (cur.has_value() && ++guard <= core::kMaxFolderDepth + 1) {
        const auto it = folders_.constFind(*cur);
        if (it == folders_.constEnd()) return false;
        if (it->folder.parentId == ancestorFolderId) return true;
        cur = it->folder.parentId;
    }
    return false;
}

int SidebarModel::folderDepth(std::optional<qint64> folderId) const {
    int depth = 0;
    std::optional<qint64> cur = folderId;
    while (cur.has_value() && depth <= core::kMaxFolderDepth) {
        const auto it = folders_.constFind(*cur);
        if (it == folders_.constEnd()) break;
        ++depth;
        cur = it->folder.parentId;
    }
    return depth;
}

int SidebarModel::folderSubtreeHeight(qint64 folderId) const {
    return folderSubtreeHeightImpl(folderId, core::kMaxFolderDepth + 1);
}

int SidebarModel::folderSubtreeHeightImpl(qint64 folderId, int remainingDepth) const {
    if (remainingDepth <= 0) return 0;
    const auto it = folders_.constFind(folderId);
    if (it == folders_.constEnd()) return 0;
    int maxChild = 0;
    for (const qint64 childId : it->childFolderIds) {
        maxChild = std::max(maxChild, folderSubtreeHeightImpl(childId, remainingDepth - 1));
    }
    return 1 + maxChild;
}

QVector<qint64>& SidebarModel::childFolderList(std::optional<qint64> parentId) {
    return parentId.has_value() ? folders_[*parentId].childFolderIds : rootFolderIds_;
}

const QVector<qint64>& SidebarModel::childFolderList(std::optional<qint64> parentId) const {
    static const QVector<qint64> kEmpty;
    if (!parentId.has_value()) return rootFolderIds_;
    const auto it = folders_.constFind(*parentId);
    return it == folders_.constEnd() ? kEmpty : it->childFolderIds;
}

QVector<qint64>& SidebarModel::childFeedList(std::optional<qint64> parentId) {
    return parentId.has_value() ? folders_[*parentId].childFeedIds : rootFeedIds_;
}

const QVector<qint64>& SidebarModel::childFeedList(std::optional<qint64> parentId) const {
    static const QVector<qint64> kEmpty;
    if (!parentId.has_value()) return rootFeedIds_;
    const auto it = folders_.constFind(*parentId);
    return it == folders_.constEnd() ? kEmpty : it->childFeedIds;
}

int SidebarModel::rowOfFolder(qint64 folderId) const {
    const auto it = folders_.constFind(folderId);
    if (it == folders_.constEnd()) return -1;
    return static_cast<int>(childFolderList(it->folder.parentId).indexOf(folderId));
}

int SidebarModel::rowOfFeed(qint64 feedId) const {
    const auto it = feeds_.constFind(feedId);
    if (it == feeds_.constEnd()) return -1;
    const int feedPos = static_cast<int>(childFeedList(it->feed.folderId).indexOf(feedId));
    if (feedPos < 0) return -1;
    return static_cast<int>(childFolderList(it->feed.folderId).size()) + feedPos;
}

QModelIndex SidebarModel::parentIndexFor(std::optional<qint64> folderId) const {
    if (!folderId.has_value()) return indexForSection(Section::Folders);
    return indexForFolder(*folderId);
}

// ---- Icons, colours & formatting ----

void SidebarModel::ensureFeedIcon(const FeedNode& node) const {
    if (node.iconReady) return;
    node.icon = decodeFeedIcon(node.feed, &node.hasCustomIcon);
    node.iconReady = true;
}

void SidebarModel::ensureTagDotIcon(const TagNode& node) const {
    if (node.dotIconReady) return;
    node.dotIcon = tagDotIcon(node.color);
    node.dotIconReady = true;
}

QIcon SidebarModel::decodeFeedIcon(const Feed& feed, bool* customOut) {
    if (!feed.iconBlob.isEmpty()) {
        QPixmap pixmap;
        if (pixmap.loadFromData(feed.iconBlob) && !pixmap.isNull()) {
            if (pixmap.width() > kMaxDecodedIconPx || pixmap.height() > kMaxDecodedIconPx) {
                pixmap = pixmap.scaled(kMaxDecodedIconPx, kMaxDecodedIconPx, Qt::KeepAspectRatio,
                                       Qt::SmoothTransformation);
            }
            if (customOut != nullptr) *customOut = true;
            return QIcon(pixmap);
        }
    }
    if (customOut != nullptr) *customOut = false;
    return fallbackFeedIcon(feed.displayTitle(), feed.url);
}

QIcon SidebarModel::fallbackFeedIcon(const QString& title, const QString& url) {
    const int px = static_cast<int>(kIconLogicalPx * kIconDpr);
    QPixmap pixmap(px, px);
    pixmap.setDevicePixelRatio(kIconDpr);
    pixmap.fill(Qt::transparent);

    const QString seed = !title.isEmpty() ? title : url;
    const std::size_t hash = static_cast<std::size_t>(qHash(seed));
    const QColor bg(kGlyphPalette[hash % kGlyphPalette.size()]);

    QString glyph = QStringLiteral("?");
    const QString trimmed = title.trimmed();
    if (!trimmed.isEmpty()) {
        const qsizetype take =
            (trimmed.at(0).isHighSurrogate() && trimmed.size() >= 2) ? 2 : 1;
        glyph = trimmed.left(take).toUpper();
    } else if (!url.isEmpty()) {
        glyph = url.left(1).toUpper();
    }

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(bg);
    painter.drawRoundedRect(QRectF(0.5, 0.5, kIconLogicalPx - 1.0, kIconLogicalPx - 1.0), 4.0,
                            4.0);

    QFont font = painter.font();
    font.setPixelSize(10);
    font.setWeight(QFont::DemiBold);
    painter.setFont(font);
    painter.setPen(Qt::white);
    painter.drawText(QRectF(0, 0, kIconLogicalPx, kIconLogicalPx), Qt::AlignCenter, glyph);
    return QIcon(pixmap);
}

QColor SidebarModel::parseTagColor(const QString& hex) {
    static const QRegularExpression kHexColor(QStringLiteral("\\A#[0-9a-fA-F]{6}\\z"));
    if (!kHexColor.match(hex).hasMatch()) return {};
    return QColor(hex);
}

QIcon SidebarModel::tagDotIcon(const QColor& color) {
    const int px = static_cast<int>(kIconLogicalPx * kIconDpr);
    QPixmap pixmap(px, px);
    pixmap.setDevicePixelRatio(kIconDpr);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    const QColor fill = color.isValid() ? color : QColor(107, 114, 128);
    painter.setPen(Qt::NoPen);
    painter.setBrush(fill);
    painter.drawEllipse(QRectF(3.5, 3.5, 9.0, 9.0));
    return QIcon(pixmap);
}

SidebarModel::ErrorState SidebarModel::errorStateFor(const Feed& feed) {
    if (feed.disabled) return ErrorState::Disabled;
    if (feed.errorCount >= 2) return ErrorState::Warning;
    return ErrorState::None;
}

QString SidebarModel::sectionTitle(Section section) {
    switch (section) {
    case Section::SmartViews:
        return tr("Smart Views");
    case Section::SavedSearches:
        return tr("Saved Searches");
    case Section::Folders:
        return tr("Folders");
    case Section::Tags:
        return tr("Tags");
    case Section::Count:
        return {};
    }
    return {};
}

QString SidebarModel::smartViewTitle(SmartView view) {
    switch (view) {
    case SmartView::All:
        return tr("All Articles");
    case SmartView::Unread:
        return tr("Unread");
    case SmartView::Today:
        return tr("Today");
    case SmartView::Starred:
        return tr("Starred");
    case SmartView::Briefing:
        return tr("Briefing");
    case SmartView::Dashboard:
        return tr("Dashboard");
    case SmartView::Count:
        return {};
    }
    return {};
}

QVector<qint64> SidebarModel::parseArticleIdsMime(const QByteArray& bytes) {
    QVector<qint64> ids;
    const QList<QByteArray> parts = bytes.split(',');
    ids.reserve(parts.size());
    for (const QByteArray& part : parts) {
        qint64 id = 0;
        if (parseSingleId(part, &id) && !ids.contains(id)) ids.append(id);
    }
    return ids;
}

}  // namespace tide::ui
