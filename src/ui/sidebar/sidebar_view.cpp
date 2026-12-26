#include "ui/sidebar/sidebar_view.h"

#include <QClipboard>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDragMoveEvent>
#include <QGuiApplication>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPalette>
#include <QToolTip>

#include <exception>
#include <functional>

#include "core/log.h"
#include "services/article_actions.h"
#include "services/fetch_scheduler.h"
#include "ui/sidebar/sidebar_delegate.h"
#include "ui/sidebar/sidebar_dialogs.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/icon.h"

namespace tide::ui {
namespace {

template <typename T>
std::optional<T> awaitReady(QFuture<T>& future) {
    if (future.isCanceled()) return std::nullopt;
    if (future.resultCount() > 0) return future.result();
    try {
        future.waitForFinished();
        if (future.resultCount() > 0) return future.result();
    } catch (const std::exception& err) {
        core::Logger::get("ui")->error("sidebar action: {}", err.what());
    }
    return std::nullopt;
}

}  // namespace

SidebarView::SidebarView(SidebarModel& model, const AppContext& context, QWidget* parent)
    : QTreeView(parent), model_(model), context_(context) {
    delegate_ = new SidebarDelegate(context_.theme, this);
    setModel(&model_);
    setItemDelegate(delegate_);
    setHeaderHidden(true);
    setIndentation(16);
    setAnimated(false);
    setExpandsOnDoubleClick(true);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setSelectionMode(QAbstractItemView::SingleSelection);
    setSelectionBehavior(QAbstractItemView::SelectRows);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setFrameShape(QFrame::NoFrame);
    setMouseTracking(true);
    setAccessibleName(tr("Library sidebar"));

    setDropIndicatorShown(true);
    setDefaultDropAction(Qt::MoveAction);
    syncDragDropMode();

    // Forward model navigation signals so MainWindow can connect directly to SidebarView.
    connect(&model_, &SidebarModel::scopeSelected, this, &SidebarView::scopeSelected);
    connect(&model_, &SidebarModel::specialViewSelected, this, &SidebarView::specialViewSelected);
    connect(&model_, &SidebarModel::savedSearchSelected, this, &SidebarView::savedSearchSelected);
    connect(&model_, &SidebarModel::loadFailed, this, &SidebarView::operationFailed);
    connect(&model_, &SidebarModel::dragDropEnabledChanged, this, &SidebarView::syncDragDropMode);
    connect(&model_, &SidebarModel::dropRejected, this, [this](const QString& reason) {
        QToolTip::showText(QCursor::pos(), reason, this);
        emit operationFailed(reason);
    });
    connect(&model_, &SidebarModel::loaded, this, &SidebarView::expandAllSections);

    if (QItemSelectionModel* sel = selectionModel()) {
        connect(sel, &QItemSelectionModel::currentChanged, this,
                [this](const QModelIndex& current, const QModelIndex&) {
                    if (!current.isValid()) return;
                    if ((model_.flags(current) & Qt::ItemIsSelectable) == 0) return;
                    model_.selectIndex(current);
                });
    }
    connect(this, &QAbstractItemView::clicked, this, [this](const QModelIndex& idx) {
        if (!pressedOnCurrent_ || !idx.isValid()) return;
        pressedOnCurrent_ = false;
        if ((model_.flags(idx) & Qt::ItemIsSelectable) == 0) return;
        model_.selectIndex(idx);
    });

    if (context_.theme != nullptr) {
        connect(context_.theme, &ThemeManager::changed, this, &SidebarView::applyTheme);
    }
    applyTheme();
    expandAllSections();
}

SidebarView::~SidebarView() = default;

void SidebarView::applyTheme() {
    const Theme& theme = themeOf(context_.theme);
    QPalette pal = palette();
    pal.setColor(QPalette::Base, theme.rail);
    pal.setColor(QPalette::Window, theme.rail);
    pal.setColor(QPalette::Text, theme.text);
    pal.setColor(QPalette::Highlight, theme.selection);
    pal.setColor(QPalette::HighlightedText, theme.text);
    setPalette(pal);
    if (viewport() != nullptr) {
        viewport()->setPalette(pal);
        viewport()->update();
    }
}

void SidebarView::expandAllSections() {
    for (int i = 0; i < static_cast<int>(SidebarModel::Section::Count); ++i) {
        const QModelIndex idx = model_.indexForSection(static_cast<SidebarModel::Section>(i));
        if (idx.isValid()) setExpanded(idx, true);
    }
}

void SidebarView::syncDragDropMode() {
    const bool dnd = model_.isDragDropEnabled();
    setDragEnabled(dnd);
    setAcceptDrops(dnd);
    setDragDropMode(dnd ? QAbstractItemView::DragDrop : QAbstractItemView::NoDragDrop);
}

void SidebarView::selectAndReveal(const QModelIndex& index) {
    if (!index.isValid()) return;
    QModelIndex ancestor = index.parent();
    while (ancestor.isValid()) {
        setExpanded(ancestor, true);
        ancestor = ancestor.parent();
    }
    const bool alreadyCurrent = (currentIndex() == index);
    setCurrentIndex(index);
    scrollTo(index, QAbstractItemView::EnsureVisible);
    if (alreadyCurrent && (model_.flags(index) & Qt::ItemIsSelectable) != 0) {
        model_.selectIndex(index);
    }
}

void SidebarView::selectSmartView(SidebarModel::SmartView view) {
    selectAndReveal(model_.indexForSmartView(view));
}

void SidebarView::selectFeed(qint64 feedId) {
    selectAndReveal(model_.indexForFeed(feedId));
}

void SidebarView::selectFolder(qint64 folderId) {
    selectAndReveal(model_.indexForFolder(folderId));
}

void SidebarView::selectTag(qint64 tagId) {
    selectAndReveal(model_.indexForTag(tagId));
}

void SidebarView::selectSavedSearch(qint64 savedSearchId) {
    selectAndReveal(model_.indexForSavedSearch(savedSearchId));
}

void SidebarView::selectScope(const Scope& scope) {
    switch (scope.kind) {
    case Scope::Kind::All:
        selectSmartView(SidebarModel::SmartView::All);
        break;
    case Scope::Kind::Unread:
        selectSmartView(SidebarModel::SmartView::Unread);
        break;
    case Scope::Kind::Today:
        selectSmartView(SidebarModel::SmartView::Today);
        break;
    case Scope::Kind::Starred:
        selectSmartView(SidebarModel::SmartView::Starred);
        break;
    case Scope::Kind::Digest:
        selectSmartView(SidebarModel::SmartView::Briefing);
        break;
    case Scope::Kind::Feed:
        selectFeed(scope.id);
        break;
    case Scope::Kind::Folder:
        selectFolder(scope.id);
        break;
    case Scope::Kind::Tag:
        selectTag(scope.id);
        break;
    case Scope::Kind::Search:
        break;
    }
}

void SidebarView::triggerMarkScopeRead(const Scope& scope) {
    if (context_.articleActions != nullptr) {
        context_.articleActions->markScopeRead(scope);
    }
    emit markScopeReadRequested(scope);
}

void SidebarView::handleLibraryResult(QFuture<services::LibraryResult> future) {
    future.then(this, [this](QFuture<services::LibraryResult> done) {
        const auto res = awaitReady(done);
        if (res && !res->ok()) emit operationFailed(res->error);
    });
}

// ---- Events ----

void SidebarView::dragMoveEvent(QDragMoveEvent* event) {
    QTreeView::dragMoveEvent(event);
    if (event->isAccepted()) {
        QToolTip::hideText();
        return;
    }
    if (event->mimeData() != nullptr) {
        const QPoint pos = event->position().toPoint();
        const QModelIndex target = indexAt(pos);
        if (target.isValid()) {
            SidebarModel::MoveValidation check =
                model_.validateDrop(event->mimeData(), -1, -1, target);
            // When hovering over a feed or child inside a descendant folder, also probe its parent
            // folder so cycle/depth tooltips still surface (T5.1 #2).
            if (!check.valid && check.reason.isEmpty() && target.parent().isValid()) {
                check = model_.validateDrop(event->mimeData(), -1, -1, target.parent());
            }
            if (!check.valid && !check.reason.isEmpty()) {
                QToolTip::showText(viewport()->mapToGlobal(pos), check.reason, this);
            }
        }
    }
}

void SidebarView::mousePressEvent(QMouseEvent* event) {
    const QModelIndex clickedIdx = indexAt(event->position().toPoint());
    pressedOnCurrent_ = clickedIdx.isValid() && clickedIdx == currentIndex();
    QTreeView::mousePressEvent(event);
}

void SidebarView::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        const QModelIndex current = currentIndex();
        if (current.isValid() && (model_.flags(current) & Qt::ItemIsSelectable) != 0) {
            model_.selectIndex(current);
            event->accept();
            return;
        }
    }
    QTreeView::keyPressEvent(event);
}

void SidebarView::contextMenuEvent(QContextMenuEvent* event) {
    const QModelIndex idx = indexAt(event->pos());
    std::unique_ptr<QMenu> menu = buildContextMenu(idx);
    if (!menu || menu->isEmpty()) return;
    menu->exec(event->globalPos());
}

// ---- Context menus (T5.1 #3, T5.2, T5.3 #4, 05 §2) ----

std::unique_ptr<QMenu> SidebarView::buildContextMenu(const QModelIndex& index) {
    if (!index.isValid()) return nullptr;
    const Theme& theme = themeOf(context_.theme);
    const auto kind =
        static_cast<SidebarModel::NodeKind>(index.data(SidebarModel::NodeKindRole).toInt());
    const qint64 entityId = index.data(SidebarModel::EntityIdRole).toLongLong();

    auto menu = std::make_unique<QMenu>(this);

    switch (kind) {
    case SidebarModel::NodeKind::Feed: {
        const Feed* feed = model_.feedById(entityId);
        if (feed == nullptr) return nullptr;
        const QString feedUrl = feed->url;

        QAction* refreshAct =
            menu->addAction(makeIcon(Icon::Refresh, theme.text, 16), tr("Refresh Now"));
        connect(refreshAct, &QAction::triggered, this, [this, entityId] {
            if (context_.scheduler != nullptr) context_.scheduler->refresh({entityId});
            emit refreshFeedRequested(entityId);
        });

        QAction* markReadAct =
            menu->addAction(makeIcon(Icon::MarkRead, theme.text, 16), tr("Mark Feed Read"));
        connect(markReadAct, &QAction::triggered, this,
                [this, entityId] { triggerMarkScopeRead(Scope::feed(entityId)); });

        menu->addSeparator();

        QAction* renameAct = menu->addAction(makeIcon(Icon::Edit, theme.text, 16), tr("Rename…"));
        connect(renameAct, &QAction::triggered, this,
                [this, entityId] { promptRenameFeed(entityId); });

        QAction* moveAct =
            menu->addAction(makeIcon(Icon::Folder, theme.text, 16), tr("Move to Folder…"));
        connect(moveAct, &QAction::triggered, this, [this, entityId] { promptMoveFeed(entityId); });

        QAction* settingsAct =
            menu->addAction(makeIcon(Icon::Sliders, theme.text, 16), tr("Edit Settings…"));
        connect(settingsAct, &QAction::triggered, this,
                [this, entityId] { emit feedSettingsRequested(entityId); });

        QAction* diagAct =
            menu->addAction(makeIcon(Icon::Warning, theme.text, 16), tr("View Fetch Diagnostics…"));
        connect(diagAct, &QAction::triggered, this,
                [this, entityId] { emit feedDiagnosticsRequested(entityId); });

        QAction* copyAct =
            menu->addAction(makeIcon(Icon::Copy, theme.text, 16), tr("Copy Feed URL"));
        connect(copyAct, &QAction::triggered, this, [this, feedUrl] {
            if (QClipboard* clip = QGuiApplication::clipboard()) clip->setText(feedUrl);
            emit feedUrlCopied(feedUrl);
        });

        menu->addSeparator();

        QAction* unsubAct =
            menu->addAction(makeIcon(Icon::Trash, theme.danger, 16), tr("Unsubscribe…"));
        connect(unsubAct, &QAction::triggered, this,
                [this, entityId] { promptUnsubscribeFeed(entityId); });
        return menu;
    }

    case SidebarModel::NodeKind::Folder: {
        QAction* markReadAct =
            menu->addAction(makeIcon(Icon::MarkRead, theme.text, 16), tr("Mark Folder Read"));
        connect(markReadAct, &QAction::triggered, this, [this, entityId] {
            triggerMarkScopeRead(Scope::folder(entityId, /*includeSubfolders=*/true));
        });

        menu->addSeparator();

        QAction* newSubAct =
            menu->addAction(makeIcon(Icon::Plus, theme.text, 16), tr("New Subfolder…"));
        connect(newSubAct, &QAction::triggered, this,
                [this, entityId] { promptNewFolder(entityId); });

        QAction* renameAct = menu->addAction(makeIcon(Icon::Edit, theme.text, 16), tr("Rename…"));
        connect(renameAct, &QAction::triggered, this,
                [this, entityId] { promptRenameFolder(entityId); });

        menu->addSeparator();

        QAction* deleteAct =
            menu->addAction(makeIcon(Icon::Trash, theme.danger, 16), tr("Delete Folder…"));
        connect(deleteAct, &QAction::triggered, this,
                [this, entityId] { promptDeleteFolder(entityId); });
        return menu;
    }

    case SidebarModel::NodeKind::Tag: {
        QAction* markReadAct =
            menu->addAction(makeIcon(Icon::MarkRead, theme.text, 16), tr("Mark Tag Read"));
        connect(markReadAct, &QAction::triggered, this,
                [this, entityId] { triggerMarkScopeRead(Scope::tag(entityId)); });

        QAction* editAct = menu->addAction(makeIcon(Icon::Edit, theme.text, 16), tr("Edit Tag…"));
        connect(editAct, &QAction::triggered, this, [this, entityId] { promptEditTag(entityId); });

        menu->addSeparator();

        QAction* deleteAct =
            menu->addAction(makeIcon(Icon::Trash, theme.danger, 16), tr("Delete Tag…"));
        connect(deleteAct, &QAction::triggered, this,
                [this, entityId] { promptDeleteTag(entityId); });
        return menu;
    }

    case SidebarModel::NodeKind::SavedSearch: {
        QAction* editAct =
            menu->addAction(makeIcon(Icon::Edit, theme.text, 16), tr("Rename / Edit…"));
        connect(editAct, &QAction::triggered, this,
                [this, entityId] { promptEditSavedSearch(entityId); });

        menu->addSeparator();

        QAction* deleteAct =
            menu->addAction(makeIcon(Icon::Trash, theme.danger, 16), tr("Delete Saved Search…"));
        connect(deleteAct, &QAction::triggered, this,
                [this, entityId] { promptDeleteSavedSearch(entityId); });
        return menu;
    }

    case SidebarModel::NodeKind::Section: {
        const auto section = static_cast<SidebarModel::Section>(entityId);
        if (section == SidebarModel::Section::Folders) {
            QAction* newFolderAct =
                menu->addAction(makeIcon(Icon::Plus, theme.text, 16), tr("New Folder…"));
            connect(newFolderAct, &QAction::triggered, this,
                    [this] { promptNewFolder(std::nullopt); });
            return menu;
        }
        if (section == SidebarModel::Section::Tags) {
            QAction* newTagAct =
                menu->addAction(makeIcon(Icon::Plus, theme.text, 16), tr("New Tag…"));
            connect(newTagAct, &QAction::triggered, this, [this] { promptNewTag(); });
            return menu;
        }
        return nullptr;
    }

    case SidebarModel::NodeKind::SmartView: {
        if (const auto scope = model_.scopeForIndex(index)) {
            if (scope->kind != Scope::Kind::Digest) {
                QAction* markReadAct =
                    menu->addAction(makeIcon(Icon::MarkRead, theme.text, 16), tr("Mark All Read"));
                connect(markReadAct, &QAction::triggered, this,
                        [this, scope = *scope] { triggerMarkScopeRead(scope); });
                return menu;
            }
        }
        return nullptr;
    }
    }
    return nullptr;
}

// ---- Interactive prompts ----

void SidebarView::promptNewFolder(std::optional<qint64> parentId) {
    bool ok = false;
    const QString name =
        QInputDialog::getText(this, parentId ? tr("New Subfolder") : tr("New Folder"),
                              tr("Folder name:"), QLineEdit::Normal, {}, &ok);
    if (!ok) return;
    handleLibraryResult(model_.library().addFolder(name, parentId));
}

void SidebarView::promptRenameFolder(qint64 folderId) {
    const Folder* folder = model_.folderById(folderId);
    if (folder == nullptr) return;
    bool ok = false;
    const QString name =
        QInputDialog::getText(this, tr("Rename Folder"), tr("Folder name:"), QLineEdit::Normal,
                              folder->name, &ok);
    if (!ok) return;
    handleLibraryResult(model_.library().renameFolder(folderId, name));
}

void SidebarView::promptDeleteFolder(qint64 folderId) {
    const Folder* folder = model_.folderById(folderId);
    if (folder == nullptr) return;
    const QString folderName = folder->name;

    // Fetch subfolder, feed, and rule cascade counts in ONE SQL query before confirming (T5.1 #4).
    model_.library()
        .folderImpact(folderId)
        .then(this, [this, folderId, folderName](QFuture<storage::FolderImpact> future) {
            const auto impact = awaitReady(future);
            if (!impact) {
                emit operationFailed(tr("Could not inspect folder contents before deleting."));
                return;
            }
            if (!confirmDeleteFolder(this, folderName, *impact)) return;
            handleLibraryResult(model_.library().removeFolder(folderId));
        });
}

void SidebarView::promptRenameFeed(qint64 feedId) {
    const Feed* feed = model_.feedById(feedId);
    if (feed == nullptr) return;
    bool ok = false;
    const QString name = QInputDialog::getText(
        this, tr("Rename Feed"), tr("Custom title (leave blank to restore original):"),
        QLineEdit::Normal, feed->displayTitle(), &ok);
    if (!ok) return;
    handleLibraryResult(model_.library().renameFeed(feedId, name));
}

void SidebarView::promptMoveFeed(qint64 feedId) {
    const Feed* feed = model_.feedById(feedId);
    if (feed == nullptr) return;

    QVector<MoveToFolderDialog::FolderChoice> choices;
    choices.append({std::nullopt, tr("(Root — Uncategorized)")});

    const QModelIndex rootSection = model_.indexForSection(SidebarModel::Section::Folders);
    std::function<void(const QModelIndex&, int)> collectFolders = [&](const QModelIndex& parent,
                                                                      int depth) {
        const int count = model_.rowCount(parent);
        for (int r = 0; r < count; ++r) {
            const QModelIndex child = model_.index(r, 0, parent);
            const auto kind =
                static_cast<SidebarModel::NodeKind>(child.data(SidebarModel::NodeKindRole).toInt());
            if (kind != SidebarModel::NodeKind::Folder) continue;
            const qint64 fid = child.data(SidebarModel::EntityIdRole).toLongLong();
            const QString prefix = QString(depth * 2, QLatin1Char(' '));
            choices.append({fid, prefix + child.data(Qt::DisplayRole).toString()});
            collectFolders(child, depth + 1);
        }
    };
    collectFolders(rootSection, 0);

    MoveToFolderDialog dlg(choices, feed->folderId, this);
    if (dlg.exec() != QDialog::Accepted) return;
    handleLibraryResult(model_.moveFeed(feedId, dlg.selectedFolderId(), -1));
}

void SidebarView::promptUnsubscribeFeed(qint64 feedId) {
    const Feed* feed = model_.feedById(feedId);
    if (feed == nullptr) return;
    const QString title = feed->displayTitle();

    model_.feedRuleCount(feedId).then(this, [this, feedId, title](QFuture<int> future) {
        const int rules = awaitReady(future).value_or(0);
        if (!confirmUnsubscribeFeed(this, title, rules)) return;
        // Cancel any in-flight fetch before deleting (T5.1 #3), even if SidebarModel was
        // constructed without a scheduler pointer.
        if (context_.scheduler != nullptr) context_.scheduler->cancelFeed(feedId);
        handleLibraryResult(model_.library().removeFeed(feedId));
    });
}

void SidebarView::promptNewTag() {
    TagEditDialog dlg({}, {}, this);
    if (dlg.exec() != QDialog::Accepted) return;
    handleLibraryResult(model_.library().addTag(dlg.tagName(), dlg.tagColor()));
}

void SidebarView::promptEditTag(qint64 tagId) {
    const Tag* tag = model_.tagById(tagId);
    if (tag == nullptr) return;
    TagEditDialog dlg(tag->name, tag->color, this);
    if (dlg.exec() != QDialog::Accepted) return;
    handleLibraryResult(model_.library().updateTag(tagId, dlg.tagName(), dlg.tagColor()));
}

void SidebarView::promptDeleteTag(qint64 tagId) {
    const Tag* tag = model_.tagById(tagId);
    if (tag == nullptr) return;
    if (!confirmDeleteTag(this, tag->name)) return;
    handleLibraryResult(model_.library().removeTag(tagId));
}

void SidebarView::promptEditSavedSearch(qint64 savedSearchId) {
    const storage::SavedSearch* search = model_.savedSearchById(savedSearchId);
    if (search == nullptr) return;
    SavedSearchEditDialog dlg(*search, this);
    if (dlg.exec() != QDialog::Accepted) return;
    handleLibraryResult(model_.updateSavedSearch(dlg.result()));
}

void SidebarView::promptDeleteSavedSearch(qint64 savedSearchId) {
    const storage::SavedSearch* search = model_.savedSearchById(savedSearchId);
    if (search == nullptr) return;
    if (!confirmDeleteSavedSearch(this, search->name)) return;
    handleLibraryResult(model_.library().removeSavedSearch(savedSearchId));
}

}  // namespace tide::ui
