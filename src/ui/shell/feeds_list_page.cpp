#include "ui/shell/feeds_list_page.h"

#include <QCheckBox>
#include <QClipboard>
#include <QDataStream>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QGuiApplication>
#include <QInputDialog>
#include <QKeyEvent>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPixmap>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QToolTip>
#include <QVBoxLayout>

#include <functional>

#include "services/fetch_scheduler.h"
#include "storage/repositories/rule_repository.h"
#include "storage/repositories/saved_search_repository.h"
#include "storage/storage_engine.h"
#include "storage/storage_signals.h"
#include "ui/dialogs/feed_diagnostics_dialog.h"
#include "ui/dialogs/feed_settings_dialog.h"
#include "ui/sidebar/sidebar_dialogs.h"
#include "ui/sidebar/sidebar_model.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/icon.h"
#include "ui/widgets/refresh_indicator.h"
#include "ui/widgets/state_view.h"
#include "ui/widgets/tab_strip.h"
#include "ui/widgets/toast.h"

namespace tide::ui {
namespace {

enum ItemKind { KindFeed = 1, KindFolder, KindTag, KindSavedSearch, KindHeader };
constexpr int kKindRole = Qt::UserRole + 1;
constexpr int kIdRole = Qt::UserRole + 2;
constexpr int kQueryRole = Qt::UserRole + 3;
constexpr int kUnreadRole = Qt::UserRole + 4;
constexpr int kFailingRole = Qt::UserRole + 5;
constexpr int kDepthRole = Qt::UserRole + 6;
constexpr int kDisabledRole = Qt::UserRole + 7;

// The header that stands for the top level of the folder tree; other headers have id 0.
constexpr qint64 kFoldersHeader = 1;
constexpr int kIndent = 16;
const QString kRowMime = QStringLiteral("application/x-tide-library-row");

constexpr int kRowHeight = 36;
constexpr int kIconSize = 16;
constexpr int kGap = 8;
constexpr int kFailingAfter = 2;  // Consecutive errors before a feed is marked (05 §2).

// A row as the design draws it: icon, name, green unread count, chevron.
class FeedRowDelegate final : public QStyledItemDelegate {
public:
    FeedRowDelegate(ThemeManager* theme, QObject* parent)
        : QStyledItemDelegate(parent), theme_(theme) {}

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        return {QStyledItemDelegate::sizeHint(option, index).width(), kRowHeight};
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        if (index.data(kKindRole).toInt() == KindHeader) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }
        const Theme& theme = themeOf(theme_);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);

        const QRect row = option.rect.adjusted(6, 1, -6, -1);
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        if (selected || option.state.testFlag(QStyle::State_MouseOver)) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(selected ? theme.selection : theme.raised);
            painter->drawRoundedRect(row, 7, 7);
        }

        const int top = row.center().y() - kIconSize / 2;
        int left = row.left() + kGap + index.data(kDepthRole).toInt() * kIndent;
        qvariant_cast<QIcon>(index.data(Qt::DecorationRole))
            .paint(painter, QRect(left, top, kIconSize, kIconSize));
        left += kIconSize + kGap;

        int right = row.right() - kGap;
        paintIcon(painter, Icon::Chevron, QRectF(right - 12, top + 2, 12, 12), theme.muted);
        right -= 12 + kGap;

        const int unread = index.data(kUnreadRole).toInt();
        if (unread > 0) {
            const QString count = QString::number(unread);
            const int width = option.fontMetrics.horizontalAdvance(count);
            painter->setPen(theme.fresh);
            painter->drawText(QRect(right - width, row.top(), width, row.height()),
                              Qt::AlignCenter, count);
            right -= width + kGap;
        }
        if (index.data(kDisabledRole).toBool()) {
            const QString off = FeedsListPage::tr("Off");
            const int width = option.fontMetrics.horizontalAdvance(off) + 12;
            const QRect pill(right - width, row.center().y() - 8, width, 17);
            painter->setPen(theme.danger);
            painter->setBrush(Qt::NoBrush);
            painter->drawRoundedRect(pill, 8, 8);
            painter->drawText(pill, Qt::AlignCenter, off);
            right -= width + kGap;
        } else if (index.data(kFailingRole).toBool()) {
            paintIcon(painter, Icon::Warning, QRectF(right - 14, top + 1, 14, 14), theme.star);
            right -= 14 + kGap;
        }

        painter->setPen(theme.text);
        const QRect name(left, row.top(), right - left, row.height());
        painter->drawText(name, Qt::AlignVCenter | Qt::AlignLeft,
                          option.fontMetrics.elidedText(index.data(Qt::DisplayRole).toString(),
                                                        Qt::ElideRight, name.width()));
        painter->restore();
    }

private:
    ThemeManager* theme_;
};

QIcon iconForFeed(const Feed& feed) {
    QPixmap pixmap;
    if (!feed.iconBlob.isEmpty() && pixmap.loadFromData(feed.iconBlob)) return QIcon(pixmap);
    return SidebarModel::fallbackFeedIcon(feed.displayTitle(), feed.url);
}

// A list whose feed and folder rows can be dragged. The page decides what a drop means and writes
// it; the rows are never moved by Qt, they follow storage.
class LibraryList final : public QListWidget {
public:
    using QListWidget::QListWidget;

    // Whether the dragged row can be dropped at `position` in the viewport; with `apply`, drops it.
    std::function<bool(int kind, qint64 id, const QPoint& position, bool apply)> drop;

protected:
    QStringList mimeTypes() const override { return {kRowMime}; }

    QMimeData* mimeData(const QList<QListWidgetItem*>& items) const override {
        if (items.isEmpty()) return nullptr;
        auto* data = new QMimeData;
        data->setData(kRowMime, QByteArray::number(items.first()->data(kKindRole).toInt()) + ':'
                                    + QByteArray::number(items.first()->data(kIdRole).toLongLong()));
        return data;
    }

    void dragEnterEvent(QDragEnterEvent* event) override {
        QListWidget::dragEnterEvent(event);
        if (event->mimeData()->hasFormat(kRowMime)) event->acceptProposedAction();
    }

    void dragMoveEvent(QDragMoveEvent* event) override {
        QListWidget::dragMoveEvent(event);  // Scrolls at the edges and shows where it would land.
        if (handle(event, false)) {
            event->setDropAction(Qt::CopyAction);
            event->accept();
        } else {
            event->ignore();
        }
    }

    void dropEvent(QDropEvent* event) override {
        if (handle(event, true)) {
            // Not a move: Qt would then delete the dragged row itself.
            event->setDropAction(Qt::CopyAction);
            event->accept();
        } else {
            event->ignore();
        }
        stopAutoScroll();
        setState(NoState);
        viewport()->update();
    }

private:
    bool handle(const QDropEvent* event, bool apply) const {
        const QByteArrayList parts = event->mimeData()->data(kRowMime).split(':');
        return drop && parts.size() == 2
            && drop(parts[0].toInt(), parts[1].toLongLong(), event->position().toPoint(), apply);
    }
};

struct TreeFolder {
    Folder folder;
    int depth = 0;
};

// Every folder, each followed by its subfolders, keeping the stored order among siblings. A folder
// whose parent is missing, or that is part of a cycle, is shown at the top level.
QVector<TreeFolder> folderTree(const QVector<Folder>& folders) {
    QSet<qint64> known;
    for (const Folder& folder : folders) known.insert(folder.id);
    QHash<qint64, QVector<Folder>> children;
    QVector<Folder> roots;
    for (const Folder& folder : folders) {
        if (folder.parentId && known.contains(*folder.parentId)) {
            children[*folder.parentId].append(folder);
        } else {
            roots.append(folder);
        }
    }
    QVector<TreeFolder> out;
    QSet<qint64> seen;
    const std::function<void(const Folder&, int)> add = [&](const Folder& folder, int depth) {
        if (seen.contains(folder.id)) return;
        seen.insert(folder.id);
        out.append({folder, depth});
        for (const Folder& child : children.value(folder.id)) add(child, depth + 1);
    };
    for (const Folder& folder : std::as_const(roots)) add(folder, 0);
    for (const Folder& folder : folders) add(folder, 0);
    return out;
}

// Whether `folderId` is `ancestorId` or lies inside it.
bool isWithin(const QVector<Folder>& folders, qint64 folderId, qint64 ancestorId) {
    QHash<qint64, qint64> parents;
    for (const Folder& folder : folders) parents.insert(folder.id, folder.parentId.value_or(0));
    QSet<qint64> seen;
    for (qint64 id = folderId; id != 0 && !seen.contains(id); id = parents.value(id)) {
        if (id == ancestorId) return true;
        seen.insert(id);
    }
    return false;
}

// The ids of the folders under `parentId`, or of its feeds, in the order they are shown.
QVector<qint64> siblingIds(const services::LibrarySnapshot& snapshot, bool folders,
                           std::optional<qint64> parentId) {
    QVector<qint64> ids;
    if (folders) {
        for (const Folder& folder : snapshot.folders) {
            if (folder.parentId == parentId) ids.append(folder.id);
        }
    } else {
        for (const Feed& feed : snapshot.feeds) {
            if (feed.folderId == parentId) ids.append(feed.id);
        }
    }
    return ids;
}

std::optional<Feed> feedById(const services::LibrarySnapshot& snapshot, qint64 id) {
    for (const Feed& feed : snapshot.feeds) {
        if (feed.id == id) return feed;
    }
    return std::nullopt;
}

std::optional<Folder> folderById(const services::LibrarySnapshot& snapshot, qint64 id) {
    for (const Folder& folder : snapshot.folders) {
        if (folder.id == id) return folder;
    }
    return std::nullopt;
}

}  // namespace

FeedsListPage::FeedsListPage(const AppContext& context, QWidget* parent)
    : QWidget(parent), context_(context) {
    setObjectName(QStringLiteral("feedsListPage"));
    setAccessibleName(tr("Feeds and folders"));

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    tabs_ = new TabStrip(context.theme, this);
    tabs_->addTab(tr("My feeds"));
    tabs_->addTab(tr("My folders"));
    layout->addWidget(tabs_);
    layout->addWidget(new RefreshIndicator(context.scheduler, context.theme, this));

    showFeeds_ = new QCheckBox(tr("Show feeds in folders"), this);
    showFeeds_->setObjectName(QStringLiteral("feedsListPage.showFeeds"));
    showFeeds_->setAccessibleName(tr("Show feeds in folders"));
    showFeeds_->setContentsMargins(8, 4, 8, 4);
    showFeeds_->setVisible(false);
    layout->addWidget(showFeeds_);
    connect(showFeeds_, &QCheckBox::toggled, this, [this] { rebuildList(); });

    auto* list = new LibraryList(this);
    list->drop = [this](int kind, qint64 id, const QPoint& position, bool apply) {
        return dropRow(kind, id, position, apply);
    };
    list_ = list;
    list_->setDragDropMode(QAbstractItemView::DragDrop);
    list_->setDefaultDropAction(Qt::MoveAction);
    list_->setDropIndicatorShown(true);
    list_->setObjectName(QStringLiteral("feedsListPage.list"));
    list_->setAccessibleName(tr("Subscriptions list"));
    list_->setContextMenuPolicy(Qt::CustomContextMenu);
    list_->setItemDelegate(new FeedRowDelegate(context.theme, list_));
    list_->setMouseTracking(true);
    list_->setFrameShape(QFrame::NoFrame);
    list_->installEventFilter(this);
    if (context.theme != nullptr) {
        // The icons are drawn in a theme colour, so they are rebuilt with it.
        connect(context.theme, &ThemeManager::changed, this, [this] { rebuildList(); });
    }
    layout->addWidget(list_, 1);
    state_ = new StateView(context.theme, this);
    state_->setVisible(false);
    layout->addWidget(state_, 1);
    connect(state_, &StateView::actionTriggered, this, [this] {
        if (loadFailed_) reload();
        else emit addFeedRequested();
    });
    connect(state_, &StateView::secondActionTriggered, this, &FeedsListPage::importOpmlRequested);
    toast_ = new Toast(context.theme, this);

    connect(tabs_, &TabStrip::currentChanged, this, [this](int idx) {
        activeTab_ = idx;
        rebuildList();
    });
    connect(list_, &QListWidget::itemClicked, this, &FeedsListPage::onActivated);
    connect(list_, &QListWidget::itemActivated, this, &FeedsListPage::onActivated);
    connect(list_, &QWidget::customContextMenuRequested, this, &FeedsListPage::onContextMenu);

    if (context.engine != nullptr) {
        connect(context.engine->storageSignals(), &storage::StorageSignals::feedsChanged, this,
                &FeedsListPage::reload);
        // Posts change numbers only, so the rows stay as they are (05 §2).
        connect(context.engine->storageSignals(), &storage::StorageSignals::articlesInserted, this,
                &FeedsListPage::reloadCounts);
        connect(context.engine->storageSignals(), &storage::StorageSignals::articlesChanged, this,
                &FeedsListPage::reloadCounts);
        connect(context.engine->storageSignals(), &storage::StorageSignals::articlesRemoved, this,
                &FeedsListPage::reloadCounts);
    }

    updateState();
    reload();
}

namespace {

// What the rows are made of, unread counts apart. A fetch also changes a feed's times and
// cache tags, which no row shows.
QByteArray rowsKey(const services::LibrarySnapshot& snapshot) {
    QByteArray key;
    QDataStream out(&key, QIODevice::WriteOnly);
    out << snapshot.feeds.size();
    for (const Feed& feed : snapshot.feeds) {
        out << feed.id << feed.displayTitle() << feed.iconBlob << feed.folderId.value_or(0)
            << (feed.errorCount >= kFailingAfter) << feed.disabled << feed.lastError;
    }
    out << snapshot.folders.size();
    for (const Folder& folder : snapshot.folders) {
        out << folder.id << folder.name << folder.parentId.value_or(0) << folder.position;
    }
    out << snapshot.tags.size();
    for (const Tag& tag : snapshot.tags) out << tag.id << tag.name << tag.color;
    out << snapshot.savedSearches.size();
    for (const storage::SavedSearch& search : snapshot.savedSearches) {
        out << search.id << search.name << search.query;
    }
    return key;
}

}  // namespace

void FeedsListPage::reload() {
    if (context_.library == nullptr) return;
    context_.library->snapshot().then(this, [this](const services::LibrarySnapshot& snap) {
        loadFailed_ = !snap.error.isEmpty();
        if (loadFailed_) {
            // What was last read stays; it is better than an empty list and a zero badge.
            updateState();
            return;
        }
        // Every fetch ends here; the list is rebuilt only when its rows are not the same.
        const bool sameRows = loaded_ && rowsKey(snapshot_) == rowsKey(snap);
        loaded_ = true;
        snapshot_ = snap;
        announceTotal();
        if (sameRows) {
            patchCounts();
            updateState();
        } else {
            rebuildList();
        }
    });
}

void FeedsListPage::reloadCounts() {
    if (context_.library == nullptr) return;
    context_.library->counts().then(this, [this](const storage::LibraryCounts& counts) {
        snapshot_.counts = counts;
        announceTotal();
        patchCounts();
    });
}

void FeedsListPage::announceTotal() {
    int totalUnread = 0;
    for (const int count : std::as_const(snapshot_.counts.unreadByFeed)) totalUnread += count;
    emit totalUnreadChanged(totalUnread);
}

QHash<qint64, int> FeedsListPage::unreadByFolder() const {
    QHash<qint64, qint64> parents;
    for (const Folder& folder : snapshot_.folders) {
        if (folder.parentId) parents.insert(folder.id, *folder.parentId);
    }
    QHash<qint64, int> unreadByFolder;
    for (const Feed& feed : snapshot_.feeds) {
        const int unread = snapshot_.counts.unreadByFeed.value(feed.id, 0);
        if (unread == 0 || !feed.folderId) continue;
        QSet<qint64> seen;  // Guards against a parent cycle in a damaged database.
        for (qint64 id = *feed.folderId; id != 0 && !seen.contains(id); id = parents.value(id)) {
            seen.insert(id);
            unreadByFolder[id] += unread;
        }
    }
    return unreadByFolder;
}

namespace {

void setUnread(QListWidgetItem* item, int unread) {
    QString text = unread > 0
                       ? FeedsListPage::tr("%1, %2 unread").arg(item->text()).arg(unread)
                       : item->text();
    if (item->data(kDisabledRole).toBool()) {
        text = FeedsListPage::tr("%1, switched off").arg(text);
    }
    item->setData(kUnreadRole, unread);
    item->setData(Qt::AccessibleTextRole, text);
}

}  // namespace

void FeedsListPage::patchCounts() {
    const QHash<qint64, int> folders = unreadByFolder();
    for (int row = 0; row < list_->count(); ++row) {
        QListWidgetItem* item = list_->item(row);
        const qint64 id = item->data(kIdRole).toLongLong();
        switch (item->data(kKindRole).toInt()) {
            case KindFeed:
                setUnread(item, snapshot_.counts.unreadByFeed.value(id, 0));
                break;
            case KindFolder: setUnread(item, folders.value(id)); break;
            case KindTag: setUnread(item, snapshot_.counts.unreadByTag.value(id, 0)); break;
            default: break;
        }
    }
}

void FeedsListPage::updateState() {
    const bool nothing = list_->count() == 0;
    const bool asList = context_.library == nullptr || (!nothing && loaded_);
    if (!asList) {
        if (loadFailed_) {
            state_->setState(StateView::State::Error, tr("Could not load feeds"), {}, tr("Retry"));
        } else if (!loaded_) {
            state_->setState(StateView::State::Loading, tr("Loading feeds..."));
        } else if (snapshot_.feeds.isEmpty()) {
            state_->setState(StateView::State::Empty, tr("No feeds yet"),
                             tr("Add a feed, or import your subscriptions from an OPML file."),
                             tr("Add feed"), tr("Import OPML"));
        } else {
            state_->setState(StateView::State::Empty, tr("No folders or tags yet"));
        }
    }
    state_->setVisible(!asList);
    list_->setVisible(asList);
}

void FeedsListPage::rebuildList() {
    // This follows every change in storage, so on the same tab the reader keeps their place.
    const bool sameTab = shownTab_ == activeTab_;
    shownTab_ = activeTab_;
    const int scroll = sameTab ? list_->verticalScrollBar()->value() : 0;
    const QListWidgetItem* current = sameTab ? list_->currentItem() : nullptr;
    const int currentKind = current != nullptr ? current->data(kKindRole).toInt() : 0;
    const qint64 currentId = current != nullptr ? current->data(kIdRole).toLongLong() : 0;
    const bool selected = current != nullptr && current->isSelected();

    showFeeds_->setVisible(activeTab_ == 1);
    list_->setDragEnabled(activeTab_ == 1 && context_.library != nullptr);
    list_->clear();
    fillList();
    updateState();

    for (int row = 0; currentKind != 0 && row < list_->count(); ++row) {
        QListWidgetItem* item = list_->item(row);
        if (item->data(kKindRole).toInt() != currentKind
            || item->data(kIdRole).toLongLong() != currentId) {
            continue;
        }
        list_->setCurrentItem(item, selected ? QItemSelectionModel::ClearAndSelect
                                             : QItemSelectionModel::NoUpdate);
        break;
    }
    list_->doItemsLayout();  // The scroll range is known only after a layout.
    list_->verticalScrollBar()->setValue(scroll);
}

void FeedsListPage::fillList() {
    const Theme& theme = themeOf(context_.theme);
    auto addRow = [this](const QString& name, int kind, qint64 id, const QIcon& icon, int unread) {
        auto* item = new QListWidgetItem(icon, name, list_);
        item->setData(kKindRole, kind);
        item->setData(kIdRole, id);
        setUnread(item, unread);
        // Only feeds and folders are dragged.
        Qt::ItemFlags flags = item->flags() & ~Qt::ItemIsDragEnabled;
        if (kind == KindFeed || kind == KindFolder) flags |= Qt::ItemIsDragEnabled;
        if (kind == KindFolder) flags |= Qt::ItemIsDropEnabled;
        item->setFlags(flags);
        return item;
    };
    // `where` says, for a screen reader, which folder a nested row is in.
    auto setPlace = [](QListWidgetItem* item, int depth, const QString& where,
                       const QString& note = {}) {
        item->setData(kDepthRole, depth);
        QStringList lines;
        if (!where.isEmpty()) lines << tr("In folder %1").arg(where);
        if (!note.isEmpty()) lines << note;
        if (!lines.isEmpty()) {
            item->setData(Qt::AccessibleDescriptionRole, lines.join(QStringLiteral(". ")));
        }
    };
    auto addFeedRow = [&](const Feed& f, int depth, const QString& where) {
        auto* item = addRow(f.displayTitle(), KindFeed, f.id, iconForFeed(f),
                            snapshot_.counts.unreadByFeed.value(f.id, 0));
        QString note;
        if (f.errorCount >= kFailingAfter) {
            item->setData(kFailingRole, true);
            item->setToolTip(f.lastError);
            note = tr("Not updating: %1").arg(f.lastError);
        }
        if (f.disabled) {
            item->setData(kDisabledRole, true);
            note = f.lastError.isEmpty() ? tr("Switched off, so it is not updated")
                                         : tr("Switched off after: %1").arg(f.lastError);
            item->setToolTip(tr("%1. Turn it on again from the row's menu.").arg(note));
            setUnread(item, item->data(kUnreadRole).toInt());  // Now says it is off.
        }
        setPlace(item, depth, where, note);
    };

    if (activeTab_ == 0) {
        for (const Feed& f : snapshot_.feeds) addFeedRow(f, 0, {});
        return;
    }

    auto addHeader = [this](const QString& text, qint64 id = 0) {
        auto* hdr = new QListWidgetItem(text, list_);
        hdr->setData(kKindRole, KindHeader);
        hdr->setData(kIdRole, id);
        hdr->setFlags(Qt::NoItemFlags);
        QFont f = hdr->font();
        f.setWeight(QFont::DemiBold);
        hdr->setFont(f);
    };

    const bool withFeeds = showFeeds_->isChecked();
    if (!snapshot_.folders.isEmpty() || (withFeeds && !snapshot_.feeds.isEmpty())) {
        addHeader(tr("Folders"), kFoldersHeader);
        const QIcon icon = makeIcon(Icon::Folder, theme.muted);
        // A folder counts what is unread in its own feeds and in its subfolders' feeds.
        QHash<qint64, QString> names;
        for (const Folder& folder : snapshot_.folders) names.insert(folder.id, folder.name);
        const QHash<qint64, int> folderCounts = unreadByFolder();
        // A folder's feeds follow its subfolders, so they are added once its subtree has ended.
        QVector<TreeFolder> open;
        const auto closeDownTo = [&](int depth) {
            while (!open.isEmpty() && open.last().depth >= depth) {
                const TreeFolder done = open.takeLast();
                if (!withFeeds) continue;
                for (const Feed& feed : std::as_const(snapshot_.feeds)) {
                    if (feed.folderId == done.folder.id) {
                        addFeedRow(feed, done.depth + 1, done.folder.name);
                    }
                }
            }
        };
        for (const TreeFolder& node : folderTree(snapshot_.folders)) {
            closeDownTo(node.depth);
            auto* item = addRow(node.folder.name, KindFolder, node.folder.id, icon,
                                folderCounts.value(node.folder.id));
            setPlace(item, node.depth,
                     node.depth > 0 ? names.value(node.folder.parentId.value_or(0)) : QString());
            open.append(node);
        }
        closeDownTo(0);
        if (withFeeds) {
            for (const Feed& feed : std::as_const(snapshot_.feeds)) {
                if (!feed.folderId) addFeedRow(feed, 0, {});
            }
        }
    }
    if (!snapshot_.tags.isEmpty()) {
        addHeader(tr("Tags"));
        const QIcon plain = makeIcon(Icon::Tag, theme.muted);
        for (const Tag& tag : snapshot_.tags) {
            const QColor color = SidebarModel::parseTagColor(tag.color);
            addRow(QLatin1Char('#') + tag.name, KindTag, tag.id,
                   color.isValid() ? SidebarModel::tagDotIcon(color) : plain,
                   snapshot_.counts.unreadByTag.value(tag.id, 0));
        }
    }
    if (!snapshot_.savedSearches.isEmpty()) {
        addHeader(tr("Saved searches"));
        const QIcon icon = makeIcon(Icon::Search, theme.muted);
        for (const storage::SavedSearch& ss : snapshot_.savedSearches) {
            auto* item = addRow(ss.name, KindSavedSearch, ss.id, icon, 0);
            item->setData(kQueryRole, ss.query);
        }
    }
}

bool FeedsListPage::dropRow(int kind, qint64 id, const QPoint& position, bool apply) {
    const bool isFolder = kind == KindFolder;
    if (activeTab_ != 1 || context_.library == nullptr || (!isFolder && kind != KindFeed)) {
        return false;
    }
    std::optional<qint64> parent;  // The top level, unless a row says otherwise.
    int index = -1;                // The end.
    if (const QListWidgetItem* target = list_->itemAt(position)) {
        const int targetKind = target->data(kKindRole).toInt();
        const qint64 targetId = target->data(kIdRole).toLongLong();
        if (targetKind == kind && targetId == id) return false;
        const QRect rect = list_->visualItemRect(target);
        const int y = position.y() - rect.top();
        std::optional<bool> after;  // Set when the drop goes beside the row rather than into it.
        if (targetKind == KindFolder) {
            const std::optional<Folder> folder = folderById(snapshot_, targetId);
            if (!folder) return false;
            // A folder's edges reorder; its middle takes what is dropped into it.
            if (isFolder && (y < rect.height() / 4 || y >= rect.height() * 3 / 4)) {
                after = y >= rect.height() / 2;
                parent = folder->parentId;
            } else {
                parent = targetId;
            }
        } else if (targetKind == KindFeed && !isFolder) {
            const std::optional<Feed> feed = feedById(snapshot_, targetId);
            if (!feed) return false;
            after = y >= rect.height() / 2;
            parent = feed->folderId;
        } else if (targetKind != KindHeader || targetId != kFoldersHeader) {
            return false;
        }
        if (after) {
            QVector<qint64> siblings = siblingIds(snapshot_, isFolder, parent);
            siblings.removeAll(id);
            const qsizetype at = siblings.indexOf(targetId);
            if (at < 0) return false;
            index = static_cast<int>(at) + (*after ? 1 : 0);
        }
    }
    if (isFolder && parent && isWithin(snapshot_.folders, *parent, id)) {
        if (!apply) {
            QToolTip::showText(list_->viewport()->mapToGlobal(position),
                               tr("A folder cannot be moved into itself or one of its subfolders."),
                               list_);
        }
        return false;
    }
    if (apply) {
        report(isFolder ? context_.library->moveFolder(id, parent, index)
                        : context_.library->moveFeed(id, parent, index));
    }
    return true;
}

void FeedsListPage::report(QFuture<services::LibraryResult> change) {
    change.then(this, [this](const services::LibraryResult& result) {
        if (!result.ok()) toast_->showMessage(result.error);
    });
}

void FeedsListPage::moveByStep(int kind, qint64 id, int step) {
    const bool isFolder = kind == KindFolder;
    std::optional<qint64> parent;
    if (isFolder) {
        const std::optional<Folder> folder = folderById(snapshot_, id);
        if (!folder) return;
        parent = folder->parentId;
    } else {
        const std::optional<Feed> feed = feedById(snapshot_, id);
        if (!feed) return;
        parent = feed->folderId;
    }
    const QVector<qint64> siblings = siblingIds(snapshot_, isFolder, parent);
    const int at = static_cast<int>(siblings.indexOf(id)) + step;
    if (at < 0 || at >= siblings.size()) return;
    report(isFolder ? context_.library->moveFolder(id, parent, at)
                    : context_.library->moveFeed(id, parent, at));
}

void FeedsListPage::promptMove(int kind, qint64 id) {
    const bool isFolder = kind == KindFolder;
    std::optional<qint64> current;
    if (isFolder) {
        const std::optional<Folder> folder = folderById(snapshot_, id);
        if (!folder) return;
        current = folder->parentId;
    } else {
        const std::optional<Feed> feed = feedById(snapshot_, id);
        if (!feed) return;
        current = feed->folderId;
    }
    QVector<MoveToFolderDialog::FolderChoice> choices;
    choices.append({std::nullopt, isFolder ? tr("(Top level)") : tr("(No folder)")});
    for (const TreeFolder& node : folderTree(snapshot_.folders)) {
        if (isFolder && isWithin(snapshot_.folders, node.folder.id, id)) continue;
        choices.append({node.folder.id,
                        QString(node.depth * 3, QLatin1Char(' ')) + node.folder.name});
    }
    MoveToFolderDialog dialog(choices, current, this);
    if (isFolder) dialog.setWindowTitle(tr("Move Folder"));
    if (dialog.exec() != QDialog::Accepted) return;
    const std::optional<qint64> chosen = dialog.selectedFolderId();
    if (chosen == current) return;
    report(isFolder ? context_.library->moveFolder(id, chosen)
                    : context_.library->moveFeed(id, chosen));
}

void FeedsListPage::promptNewFolder(std::optional<qint64> parentId) {
    bool ok = false;
    const QString name = QInputDialog::getText(
        this, parentId ? tr("New Subfolder") : tr("New Folder"), tr("Folder name:"),
        QLineEdit::Normal, {}, &ok);
    if (ok && !name.trimmed().isEmpty()) {
        report(context_.library->addFolder(name.trimmed(), parentId));
    }
}

void FeedsListPage::promptEditTag(qint64 tagId) {
    for (const Tag& tag : std::as_const(snapshot_.tags)) {
        if (tag.id != tagId) continue;
        TagEditDialog dialog(tag.name, tag.color, this);
        if (dialog.exec() != QDialog::Accepted) return;
        report(context_.library->updateTag(tagId, dialog.tagName(), dialog.tagColor()));
        return;
    }
}

void FeedsListPage::confirmRemoveTag(qint64 tagId, const QString& name) {
    context_.library->tagPostCount(tagId).then(this, [this, tagId, name](int posts) {
        if (confirmDeleteTag(this, name, posts)) report(context_.library->removeTag(tagId));
    });
}

void FeedsListPage::onActivated(QListWidgetItem* item) {
    if (item == nullptr) return;
    const int kind = item->data(kKindRole).toInt();
    const qint64 id = item->data(kIdRole).toLongLong();
    if (kind == KindHeader) return;

    ArticlePage page;
    page.canGoBack = true;
    page.canEdit = (kind == KindFeed || kind == KindFolder);
    if (kind == KindFeed) {
        page.scope = Scope::feed(id);
        for (const Feed& f : snapshot_.feeds) {
            if (f.id == id) {
                page.title = f.displayTitle();
                break;
            }
        }
    } else if (kind == KindFolder) {
        page.scope = Scope::folder(id, true);
        page.title = item->text();
    } else if (kind == KindTag) {
        page.scope = Scope::tag(id);
        page.title = item->text();
    } else if (kind == KindSavedSearch) {
        page.scope = Scope::search(item->data(kQueryRole).toString());
        page.title = item->text();
    }
    emit pageSelected(page);
}

bool FeedsListPage::eventFilter(QObject* watched, QEvent* event) {
    // macOS views do not activate a row on Return, which would leave the keyboard with no way in.
    if (watched == list_ && event->type() == QEvent::KeyPress) {
        const auto* press = static_cast<QKeyEvent*>(event);
        const int key = press->key();
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            onActivated(list_->currentItem());
            return true;
        }
        QListWidgetItem* current = list_->currentItem();
        // Mac keyboards have no menu key.
        if (key == Qt::Key_F10 && press->modifiers().testFlag(Qt::ShiftModifier)) {
            onContextMenu(current != nullptr ? list_->visualItemRect(current).center() : QPoint());
            return true;
        }
        // Option with an arrow reorders, as dragging does.
        if (activeTab_ == 1 && current != nullptr && context_.library != nullptr
            && press->modifiers().testFlag(Qt::AltModifier)
            && (key == Qt::Key_Up || key == Qt::Key_Down)) {
            const int kind = current->data(kKindRole).toInt();
            if (kind == KindFeed || kind == KindFolder) {
                moveByStep(kind, current->data(kIdRole).toLongLong(), key == Qt::Key_Up ? -1 : 1);
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void FeedsListPage::confirmUnsubscribe(qint64 feedId, const QString& title) {
    const auto ask = [this, feedId, title](int rules) {
        if (!confirmUnsubscribeFeed(this, title, rules)) return;
        if (context_.scheduler != nullptr) context_.scheduler->cancelFeed(feedId);
        context_.library->removeFeed(feedId);
    };
    if (context_.engine == nullptr) {
        ask(0);
        return;
    }
    // The warning says how many rules go with the feed.
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [feedId](storage::StorageContext& context) {
                     int count = 0;
                     if (storage::RuleRepository(context.db).countForFeed(feedId, &count)) count = 0;
                     return count;
                 })
        .then(this, ask);
}

void FeedsListPage::confirmRemoveFolder(qint64 folderId, const QString& name) {
    context_.library->folderImpact(folderId).then(
        this, [this, folderId, name](const storage::FolderImpact& impact) {
            if (confirmDeleteFolder(this, name, impact)) context_.library->removeFolder(folderId);
        });
}

void FeedsListPage::promptRenameSavedSearch(qint64 id, const QString& name) {
    if (context_.engine == nullptr) return;
    bool ok = false;
    const QString entered = QInputDialog::getText(this, tr("Rename saved search"), tr("Name:"),
                                                  QLineEdit::Normal, name, &ok)
                                .simplified();
    if (!ok || entered.isEmpty() || entered == name) return;
    context_.engine->submit(storage::StoragePriority::Interactive,
                            [id, entered](storage::StorageContext& context) {
                                if (!storage::SavedSearchRepository(context.db).rename(id, entered)) {
                                    context.deltas.feedsChanged();
                                }
                            });
}

void FeedsListPage::onContextMenu(const QPoint& pos) {
    if (context_.library == nullptr) return;
    buildContextMenu(list_->itemAt(pos))->exec(list_->viewport()->mapToGlobal(pos));
}

std::unique_ptr<QMenu> FeedsListPage::buildContextMenu(QListWidgetItem* item) {
    auto owned = std::make_unique<QMenu>(this);
    QMenu& menu = *owned;
    if (context_.library == nullptr) return owned;

    QAction* newFolder = menu.addAction(tr("New Folder..."));
    connect(newFolder, &QAction::triggered, this, [this] { promptNewFolder(std::nullopt); });

    // "Move to Folder..." and, where the order is on show, the two reordering commands.
    const auto addMoves = [this, &menu](int kind, qint64 id, bool reorder) {
        QAction* move = menu.addAction(tr("Move to Folder..."));
        move->setObjectName(QStringLiteral("library.move"));
        connect(move, &QAction::triggered, this, [this, kind, id] { promptMove(kind, id); });
        if (!reorder) return;
        QVector<qint64> siblings;
        if (kind == KindFolder) {
            const std::optional<Folder> folder = folderById(snapshot_, id);
            if (folder) siblings = siblingIds(snapshot_, true, folder->parentId);
        } else {
            const std::optional<Feed> feed = feedById(snapshot_, id);
            if (feed) siblings = siblingIds(snapshot_, false, feed->folderId);
        }
        QAction* up = menu.addAction(tr("Move Up"));
        up->setObjectName(QStringLiteral("library.up"));
        up->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Up));
        up->setEnabled(siblings.indexOf(id) > 0);
        connect(up, &QAction::triggered, this, [this, kind, id] { moveByStep(kind, id, -1); });
        QAction* down = menu.addAction(tr("Move Down"));
        down->setObjectName(QStringLiteral("library.down"));
        down->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Down));
        down->setEnabled(siblings.indexOf(id) >= 0 && siblings.indexOf(id) + 1 < siblings.size());
        connect(down, &QAction::triggered, this, [this, kind, id] { moveByStep(kind, id, 1); });
    };

    if (item != nullptr && item->data(kKindRole).toInt() == KindFeed) {
        const qint64 feedId = item->data(kIdRole).toLongLong();
        menu.addSeparator();
        const std::optional<Feed> feed = feedById(snapshot_, feedId);
        if (feed && feed->disabled) {
            QAction* enable = menu.addAction(tr("Turn Feed On"));
            enable->setObjectName(QStringLiteral("feed.enable"));
            connect(enable, &QAction::triggered, this,
                    [this, feedId] { report(context_.library->enableFeed(feedId)); });
        }
        if (context_.scheduler != nullptr) {
            QAction* refresh = menu.addAction(tr("Refresh feed"));
            connect(refresh, &QAction::triggered, this,
                    [this, feedId] { context_.scheduler->refresh({feedId}); });
        }
        if (context_.engine != nullptr) {
            QAction* settings = menu.addAction(tr("Feed Settings..."));
            connect(settings, &QAction::triggered, this, [this, feedId] {
                auto* dlg = new FeedSettingsDialog(feedId, context_, this);
                dlg->setAttribute(Qt::WA_DeleteOnClose);
                dlg->show();
            });
            QAction* diag = menu.addAction(tr("Diagnostics..."));
            connect(diag, &QAction::triggered, this, [this, feedId] {
                auto* dlg = new FeedDiagnosticsDialog(feedId, context_, this);
                dlg->setAttribute(Qt::WA_DeleteOnClose);
                dlg->show();
            });
        }
        QAction* rename = menu.addAction(tr("Rename..."));
        // A reload while the menu is open rebuilds the list and deletes `item`: copy the name.
        connect(rename, &QAction::triggered, this, [this, feedId, current = item->text()] {
            bool ok = false;
            const QString name = QInputDialog::getText(this, tr("Rename feed"), tr("Name:"),
                                                       QLineEdit::Normal, current, &ok);
            if (ok) context_.library->renameFeed(feedId, name.trimmed());
        });
        if (feed) {
            QAction* copy = menu.addAction(tr("Copy Feed URL"));
            copy->setObjectName(QStringLiteral("feed.copyUrl"));
            connect(copy, &QAction::triggered, this, [this, url = feed->url] {
                QGuiApplication::clipboard()->setText(url);
                toast_->showMessage(tr("Feed URL copied."));
            });
        }
        addMoves(KindFeed, feedId, activeTab_ == 1);
        QAction* del = menu.addAction(tr("Unsubscribe..."));
        connect(del, &QAction::triggered, this,
                [this, feedId, name = item->text()] { confirmUnsubscribe(feedId, name); });
    } else if (item != nullptr && item->data(kKindRole).toInt() == KindFolder) {
        const qint64 folderId = item->data(kIdRole).toLongLong();
        menu.addSeparator();
        QAction* sub = menu.addAction(tr("New Subfolder..."));
        sub->setObjectName(QStringLiteral("folder.newSubfolder"));
        connect(sub, &QAction::triggered, this,
                [this, folderId] { promptNewFolder(folderId); });
        addMoves(KindFolder, folderId, true);
        menu.addSeparator();
        QAction* del = menu.addAction(tr("Delete folder..."));
        connect(del, &QAction::triggered, this,
                [this, folderId, name = item->text()] { confirmRemoveFolder(folderId, name); });
    } else if (item != nullptr && item->data(kKindRole).toInt() == KindTag) {
        const qint64 tagId = item->data(kIdRole).toLongLong();
        menu.addSeparator();
        QAction* edit = menu.addAction(tr("Edit Tag..."));
        edit->setObjectName(QStringLiteral("tag.edit"));
        connect(edit, &QAction::triggered, this, [this, tagId] { promptEditTag(tagId); });
        QAction* del = menu.addAction(tr("Delete Tag..."));
        del->setObjectName(QStringLiteral("tag.delete"));
        // The row shows "#name"; a reload while the menu is open deletes `item`.
        connect(del, &QAction::triggered, this, [this, tagId, name = item->text().mid(1)] {
            confirmRemoveTag(tagId, name);
        });
    } else if (item != nullptr && item->data(kKindRole).toInt() == KindSavedSearch) {
        const qint64 searchId = item->data(kIdRole).toLongLong();
        // A reload while the menu is open deletes `item`: copy the name.
        const QString name = item->text();
        menu.addSeparator();
        QAction* rename = menu.addAction(tr("Rename..."));
        rename->setObjectName(QStringLiteral("savedSearch.rename"));
        connect(rename, &QAction::triggered, this,
                [this, searchId, name] { promptRenameSavedSearch(searchId, name); });
        QAction* del = menu.addAction(tr("Delete..."));
        del->setObjectName(QStringLiteral("savedSearch.delete"));
        connect(del, &QAction::triggered, this, [this, searchId, name] {
            if (confirmDeleteSavedSearch(this, name)) context_.library->removeSavedSearch(searchId);
        });
    }

    return owned;
}

}  // namespace tide::ui
