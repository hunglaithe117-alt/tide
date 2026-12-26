// Feeder-parity Feeds & Folders list page: tabs "My feeds | My folders", tags and saved searches,
// unread counts, context menus, and drill-down into an ArticlePage.
#pragma once

#include <QFuture>
#include <QHash>
#include <QWidget>

#include <memory>
#include <optional>

#include "services/library.h"
#include "ui/app_context.h"
#include "ui/article_pane.h"

class QCheckBox;
class QEvent;
class QListWidget;
class QListWidgetItem;
class QMenu;

namespace tide::ui {

class StateView;
class TabStrip;
class Toast;

class FeedsListPage : public QWidget {
    Q_OBJECT

public:
    explicit FeedsListPage(const AppContext& context, QWidget* parent = nullptr);

    void reload();

    // The context menu of `item`, which may be null, not yet shown.
    std::unique_ptr<QMenu> buildContextMenu(QListWidgetItem* item);

signals:
    void pageSelected(const tide::ui::ArticlePage& page);
    void totalUnreadChanged(int unreadCount);
    // The buttons of the view that stands in for an empty list.
    void addFeedRequested();
    void importOpmlRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void rebuildList();
    void fillList();
    // For posts that arrived, changed or left: new numbers in the rows that are there.
    void reloadCounts();
    void patchCounts();
    void announceTotal();
    // A folder counts what is unread in its own feeds and in its subfolders' feeds.
    QHash<qint64, int> unreadByFolder() const;
    // Loading, failed or empty, in place of a list with nothing in it.
    void updateState();
    void confirmUnsubscribe(qint64 feedId, const QString& title);
    void confirmRemoveFolder(qint64 folderId, const QString& name);
    void promptRenameSavedSearch(qint64 id, const QString& name);
    void promptNewFolder(std::optional<qint64> parentId);
    void promptEditTag(qint64 tagId);
    void confirmRemoveTag(qint64 tagId, const QString& name);
    // `kind` says whether `id` is a feed or a folder.
    void promptMove(int kind, qint64 id);
    void moveByStep(int kind, qint64 id, int step);
    bool dropRow(int kind, qint64 id, const QPoint& position, bool apply);
    // Says what went wrong, if the change was refused.
    void report(QFuture<services::LibraryResult> change);
    void onActivated(QListWidgetItem* item);
    void onContextMenu(const QPoint& pos);

    AppContext context_;
    services::LibrarySnapshot snapshot_;
    TabStrip* tabs_ = nullptr;
    QListWidget* list_ = nullptr;
    QCheckBox* showFeeds_ = nullptr;
    StateView* state_ = nullptr;
    bool loaded_ = false;      // A snapshot has arrived.
    bool loadFailed_ = false;  // The last one did not.
    Toast* toast_ = nullptr;
    int activeTab_ = 0;  // 0 = My feeds, 1 = My folders & tags.
    int shownTab_ = 0;   // The tab whose rows are in the list.
};

}  // namespace tide::ui
