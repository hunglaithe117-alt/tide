// The sidebar QTreeView (05 §1-2): renders SidebarModel with SidebarDelegate, handles drag/drop
// validation tooltips, keyboard navigation, scope selection, and feed/folder/tag/saved-search
// context menus.
#pragma once

#include <QMenu>
#include <QTreeView>

#include <memory>
#include <optional>

#include "core/types.h"
#include "storage/repositories/saved_search_repository.h"
#include "ui/app_context.h"
#include "ui/sidebar/sidebar_model.h"

namespace tide::ui {

class SidebarDelegate;

class SidebarView : public QTreeView {
    Q_OBJECT

public:
    SidebarView(SidebarModel& model, const AppContext& context, QWidget* parent = nullptr);
    ~SidebarView() override;

    SidebarModel& sidebarModel() { return model_; }
    const SidebarModel& sidebarModel() const { return model_; }

    // Programmatic selection helpers (also expand ancestor folders).
    void selectSmartView(SidebarModel::SmartView view);
    void selectFeed(qint64 feedId);
    void selectFolder(qint64 folderId);
    void selectTag(qint64 tagId);
    void selectSavedSearch(qint64 savedSearchId);
    void selectScope(const Scope& scope);
    void expandAllSections();

    // Builds the context menu for `index` without executing it (used by contextMenuEvent and tests).
    std::unique_ptr<QMenu> buildContextMenu(const QModelIndex& index);

public slots:
    void promptNewFolder(std::optional<qint64> parentId = std::nullopt);
    void promptRenameFolder(qint64 folderId);
    void promptDeleteFolder(qint64 folderId);

    void promptRenameFeed(qint64 feedId);
    void promptMoveFeed(qint64 feedId);
    void promptUnsubscribeFeed(qint64 feedId);

    void promptNewTag();
    void promptEditTag(qint64 tagId);
    void promptDeleteTag(qint64 tagId);

    void promptEditSavedSearch(qint64 savedSearchId);
    void promptDeleteSavedSearch(qint64 savedSearchId);

signals:
    void scopeSelected(const tide::Scope& scope);
    void specialViewSelected(tide::ui::SidebarModel::SmartView view);
    void savedSearchSelected(const tide::storage::SavedSearch& savedSearch);

    void refreshFeedRequested(qint64 feedId);
    void feedSettingsRequested(qint64 feedId);
    void feedDiagnosticsRequested(qint64 feedId);
    void markScopeReadRequested(const tide::Scope& scope);
    void feedUrlCopied(const QString& url);
    void operationFailed(const QString& message);

protected:
    void contextMenuEvent(QContextMenuEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;

private:
    void applyTheme();
    void syncDragDropMode();
    void selectAndReveal(const QModelIndex& index);
    void triggerMarkScopeRead(const Scope& scope);
    void handleLibraryResult(QFuture<services::LibraryResult> future);

    SidebarModel& model_;
    AppContext context_;
    SidebarDelegate* delegate_ = nullptr;
    bool pressedOnCurrent_ = false;
};

}  // namespace tide::ui
