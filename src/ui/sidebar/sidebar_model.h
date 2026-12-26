// The sidebar's four-section navigation tree (05 §2):
//   0. Smart Views (All, Unread, Today, Starred, Briefing, Dashboard)
//   1. Saved Searches (ordered by position)
//   2. Folders & Feeds (arbitrary nested folder tree + uncategorised feeds at root)
//   3. Tags (alphabetical, with color dot and unread count)
//
// Row identity uses a type-tagged internalId() so adding/reparenting rows never invalidates ids
// or stores dangling pointers. Unread counts are updated incrementally from StorageSignals and
// bubbled from feeds up to ancestor folders without reloading the tree.
#pragma once

#include <QAbstractItemModel>
#include <QColor>
#include <QHash>
#include <QIcon>
#include <QString>
#include <QTimeZone>
#include <QTimer>
#include <QVector>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include "core/types.h"
#include "services/library.h"
#include "storage/repositories/library_repository.h"
#include "storage/repositories/saved_search_repository.h"
#include "storage/repositories/unread_count_cache.h"

namespace tide::storage {
class StorageEngine;
}

namespace tide::services {
class ArticleActions;
class FetchScheduler;
}

namespace tide::ui {

class SidebarModel : public QAbstractItemModel {
    Q_OBJECT

public:
    enum class Section : int {
        SmartViews = 0,
        SavedSearches = 1,
        Folders = 2,
        Tags = 3,
        Count = 4,
    };

    enum class SmartView : int {
        All = 0,
        Unread = 1,
        Today = 2,
        Starred = 3,
        Briefing = 4,
        Dashboard = 5,
        Count = 6,
    };

    // High-bit tag in QModelIndex::internalId() so every entity kind occupies a disjoint id space.
    enum class NodeKind : quint8 {
        Section = 1,
        SmartView = 2,
        SavedSearch = 3,
        Folder = 4,
        Feed = 5,
        Tag = 6,
    };

    // Feed health badge state (05 §2, T4.2): Warning (amber) at errorCount >= 2; Disabled (red).
    enum class ErrorState : int {
        None = 0,
        Warning = 1,
        Disabled = 2,
    };

    enum Role {
        NodeKindRole = Qt::UserRole + 1,  // int (NodeKind)
        EntityIdRole,                     // qint64 (row id or enum value)
        SectionRole,                      // int (Section)
        SmartViewRole,                    // int (SmartView; -1 if not a smart view)
        UnreadCountRole,                  // int
        ErrorStateRole,                   // int (ErrorState)
        ErrorCountRole,                   // int (feed.errorCount)
        LastErrorRole,                    // QString (feed.lastError)
        FeedUrlRole,                      // QString (feed.url)
        TagColorRole,                     // QColor (invalid if unset)
        TagColorHexRole,                  // QString ("#rrggbb" or empty)
        SavedSearchQueryRole,             // QString
        SavedSearchNotifyRole,            // bool
        HasCustomIconRole,                // bool
    };

    struct MoveValidation {
        bool valid = true;
        QString reason;
    };

    static QString folderMimeType() { return QStringLiteral("application/x-tide-sidebar-folder"); }
    static QString feedMimeType() { return QStringLiteral("application/x-tide-sidebar-feed"); }
    static QString savedSearchMimeType() {
        return QStringLiteral("application/x-tide-sidebar-saved-search");
    }
    // Matches ArticleListModel::mimeType() so article rows can be dropped onto Tag rows.
    static QString articleIdsMimeType() {
        return QStringLiteral("application/x-tide-article-ids");
    }

    explicit SidebarModel(storage::StorageEngine& engine,
                          services::FetchScheduler* scheduler = nullptr,
                          services::ArticleActions* articleActions = nullptr,
                          QObject* parent = nullptr);
    ~SidebarModel() override;

    // QAbstractItemModel interface.
    QModelIndex index(int row, int column, const QModelIndex& parent = {}) const override;
    QModelIndex parent(const QModelIndex& child) const override;
    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;
    bool hasChildren(const QModelIndex& parent = {}) const override;

    // Drag and drop (T4.2 scaffolding, T5.1 folders/feeds, T5.2 articles onto tags, T5.3 searches).
    Qt::DropActions supportedDragActions() const override;
    Qt::DropActions supportedDropActions() const override;
    QStringList mimeTypes() const override;
    QMimeData* mimeData(const QModelIndexList& indexes) const override;
    bool canDropMimeData(const QMimeData* data, Qt::DropAction action, int row, int column,
                         const QModelIndex& parent) const override;
    bool dropMimeData(const QMimeData* data, Qt::DropAction action, int row, int column,
                      const QModelIndex& parent) override;

    void setDragDropEnabled(bool enabled);
    bool isDragDropEnabled() const { return dragDropEnabled_; }

    // Selection & scope mapping (05 §2, T4.2 #5, T5.1 #5, T5.2 #4, T5.3 #4).
    std::optional<Scope> scopeForIndex(const QModelIndex& index) const;
    bool isSpecialView(const QModelIndex& index) const;
    void selectIndex(const QModelIndex& index);

    // O(1) / fast index lookup helpers.
    QModelIndex indexForSection(Section section) const;
    QModelIndex indexForSmartView(SmartView view) const;
    QModelIndex indexForFolder(qint64 folderId) const;
    QModelIndex indexForFeed(qint64 feedId) const;
    QModelIndex indexForTag(qint64 tagId) const;
    QModelIndex indexForSavedSearch(qint64 savedSearchId) const;

    // Prefetched entity accessors (no DB access on UI thread).
    const Feed* feedById(qint64 feedId) const;
    const Folder* folderById(qint64 folderId) const;
    const Tag* tagById(qint64 tagId) const;
    const storage::SavedSearch* savedSearchById(qint64 savedSearchId) const;

    // Folder hierarchy inspection & pre-write validation (T5.1 #2).
    bool isDescendantFolder(qint64 ancestorFolderId, qint64 candidateFolderId) const;
    int folderDepth(std::optional<qint64> folderId) const;
    int folderSubtreeHeight(qint64 folderId) const;
    MoveValidation validateFolderMove(qint64 folderId, std::optional<qint64> targetParentId) const;
    MoveValidation validateDrop(const QMimeData* data, int row, int column,
                                const QModelIndex& parent) const;

    // Unread counts snapshot & aggregates.
    int totalUnread() const { return totalUnread_; }
    int unreadToday() const { return unreadToday_; }
    int starredCount() const { return starredCount_; }
    int unreadForFeed(qint64 feedId) const { return unreadByFeed_.count(feedId); }
    int unreadForFolder(qint64 folderId) const;
    int unreadForTag(qint64 tagId) const { return unreadByTag_.value(tagId, 0); }

    bool isLoaded() const { return loaded_; }
    services::Library& library() { return library_; }
    const services::Library& library() const { return library_; }

    // Saved search & tree move writes via StorageEngine (contiguous 0..n-1 in source & target).
    QFuture<services::LibraryResult> moveFolder(qint64 folderId,
                                                std::optional<qint64> targetParentId,
                                                int targetIndex = -1);
    QFuture<services::LibraryResult> moveFeed(qint64 feedId, std::optional<qint64> targetFolderId,
                                              int targetIndex = -1);
    QFuture<int> feedRuleCount(qint64 feedId);
    QFuture<services::LibraryResult> updateSavedSearch(const storage::SavedSearch& search);
    QFuture<services::LibraryResult> reorderSavedSearch(qint64 id, int targetIndex);

    // Clock injection for deterministic midnight rollover tests (T4.2).
    void setClock(std::function<qint64()> now,
                  const QTimeZone& zone = QTimeZone::systemTimeZone());
    qint64 todayStart() const;

    // Generates the deterministic fallback glyph icon for a feed without an icon blob.
    static QIcon fallbackFeedIcon(const QString& title, const QString& url = {});
    // Parses "#rrggbb" at the boundary; returns invalid QColor if empty or malformed.
    static QColor parseTagColor(const QString& hex);
    static QIcon tagDotIcon(const QColor& color);

public slots:
    void reload();
    void refreshCounts();
    void checkMidnight();

signals:
    void scopeSelected(const tide::Scope& scope);
    void specialViewSelected(tide::ui::SidebarModel::SmartView view);
    void savedSearchSelected(const tide::storage::SavedSearch& savedSearch);
    void loaded();
    void countsUpdated();
    void totalUnreadChanged(int totalUnread);
    void loadFailed(const QString& error);
    void dropRejected(const QString& reason);
    void articlesTagged(const QVector<qint64>& articleIds, qint64 tagId);
    void dragDropEnabledChanged(bool enabled);

private:
    struct FolderNode {
        Folder folder;
        QVector<qint64> childFolderIds;
        QVector<qint64> childFeedIds;
        int unreadCount = 0;
    };

    struct FeedNode {
        Feed feed;
        mutable QIcon icon;
        mutable bool hasCustomIcon = false;
        mutable bool iconReady = false;
    };

    struct TagNode {
        Tag tag;
        QColor color;
        mutable QIcon dotIcon;
        mutable bool dotIconReady = false;
        int unreadCount = 0;
    };

    struct SavedSearchNode {
        storage::SavedSearch search;
    };

    static constexpr int kTagShift = static_cast<int>(sizeof(quintptr) * 8 - 4);
    static constexpr quintptr kPayloadMask = (quintptr{1} << kTagShift) - 1;

    static constexpr quintptr encodeId(NodeKind kind, qint64 payload) noexcept {
        return (static_cast<quintptr>(static_cast<quint8>(kind)) << kTagShift)
               | (static_cast<quintptr>(payload) & kPayloadMask);
    }
    static constexpr NodeKind decodeKind(quintptr raw) noexcept {
        return static_cast<NodeKind>(raw >> kTagShift);
    }
    static constexpr qint64 decodePayload(quintptr raw) noexcept {
        return static_cast<qint64>(raw & kPayloadMask);
    }

    void assertGuiThread() const;
    void scheduleMidnightTimer();
    void requestSnapshot();
    void requestCounts();
    void applySnapshot(const services::LibrarySnapshot& snapshot);
    void applyCounts(const storage::LibraryCounts& counts);
    void applySavedSearchesDiff(const QVector<storage::SavedSearch>& next);
    void applyTagsDiff(const QVector<Tag>& next);
    void applyFoldersAndFeedsDiff(const QVector<Folder>& nextFolders,
                                  const QVector<Feed>& nextFeeds);
    void rebuildFoldersAndFeedsFromScratch(const QVector<Folder>& nextFolders,
                                           const QVector<Feed>& nextFeeds);
    void recomputeFolderCountsAndEmit();
    int computeFolderSubtreeUnread(qint64 folderId, QHash<qint64, int>* totals) const;
    int folderSubtreeHeightImpl(qint64 folderId, int remainingDepth) const;
    void ensureFeedIcon(const FeedNode& node) const;
    void ensureTagDotIcon(const TagNode& node) const;
    void applyTagToArticles(const QVector<qint64>& articleIds, qint64 tagId);

    QVector<qint64>& childFolderList(std::optional<qint64> parentId);
    const QVector<qint64>& childFolderList(std::optional<qint64> parentId) const;
    QVector<qint64>& childFeedList(std::optional<qint64> parentId);
    const QVector<qint64>& childFeedList(std::optional<qint64> parentId) const;
    int rowOfFolder(qint64 folderId) const;
    int rowOfFeed(qint64 feedId) const;
    QModelIndex parentIndexFor(std::optional<qint64> folderId) const;

    static QIcon decodeFeedIcon(const Feed& feed, bool* customOut);
    static ErrorState errorStateFor(const Feed& feed);
    static QString sectionTitle(Section section);
    static QString smartViewTitle(SmartView view);
    static QVector<qint64> parseArticleIdsMime(const QByteArray& bytes);

    storage::StorageEngine& engine_;
    services::FetchScheduler* const scheduler_;
    services::ArticleActions* const articleActions_;
    services::Library library_;

    QHash<qint64, FolderNode> folders_;
    QHash<qint64, FeedNode> feeds_;
    QHash<qint64, TagNode> tags_;
    QHash<qint64, SavedSearchNode> savedSearches_;

    QVector<qint64> rootFolderIds_;
    QVector<qint64> rootFeedIds_;
    QVector<qint64> tagOrder_;
    QVector<qint64> savedSearchOrder_;

    storage::UnreadCountCache unreadByFeed_;
    QHash<qint64, int> unreadByTag_;
    int totalUnread_ = 0;
    int unreadToday_ = 0;
    int starredCount_ = 0;

    bool loaded_ = false;
    bool dragDropEnabled_ = true;
    bool snapshotInFlight_ = false;
    bool snapshotPending_ = false;
    bool countsInFlight_ = false;
    bool countsPending_ = false;
    std::shared_ptr<std::atomic<quint64>> generation_;

    std::function<qint64()> now_;
    QTimeZone zone_;
    bool fixedZone_ = false;
    qint64 currentTodayStart_ = 0;
    QTimer midnightTimer_;
};

}  // namespace tide::ui
