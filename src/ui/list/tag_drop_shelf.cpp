#include "ui/list/tag_drop_shelf.h"

#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>

#include <algorithm>

#include "storage/repositories/tag_repository.h"
#include "storage/storage_engine.h"
#include "ui/list/article_list_model.h"
#include "ui/sidebar/sidebar_model.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {

QVector<qint64> articleIds(const QMimeData& data) {
    QVector<qint64> ids;
    for (const QByteArray& part : data.data(ArticleListModel::mimeType()).split(',')) {
        bool ok = false;
        const qint64 id = part.toLongLong(&ok);
        if (ok && id > 0) ids.append(id);
    }
    return ids;
}

}  // namespace

TagDropShelf::TagDropShelf(storage::StorageEngine& engine, const ThemeManager* theme,
                           QWidget* parent)
    : QListWidget(parent), engine_(engine), theme_(theme) {
    setAccessibleName(tr("Drop on a tag"));
    setFlow(LeftToRight);
    setWrapping(true);
    setResizeMode(Adjust);
    setSpacing(3);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setFocusPolicy(Qt::NoFocus);
    setDragDropMode(DropOnly);
    if (theme_ != nullptr) {
        connect(theme_, &ThemeManager::changed, this, &TagDropShelf::applyTheme);
    }
    applyTheme();
    reload();
}

void TagDropShelf::reload() {
    engine_
        .submit(storage::StoragePriority::Interactive,
                [](storage::StorageContext& context) {
                    QVector<Tag> tags;
                    storage::TagRepository(context.db).list(&tags);
                    return tags;
                })
        .then(this, [this](const QVector<Tag>& tags) { onLoaded(tags); });
}

void TagDropShelf::onLoaded(const QVector<Tag>& tags) {
    clear();
    for (const Tag& tag : tags) {
        auto* item = new QListWidgetItem(tag.name, this);
        item->setData(Qt::UserRole, tag.id);
        const QColor color = SidebarModel::parseTagColor(tag.color);
        if (color.isValid()) item->setIcon(SidebarModel::tagDotIcon(color));
    }
    emit loaded();
}

int TagDropShelf::heightFor(int width, int most) const {
    // Lays the chips out in rows the way the view will.
    const int room = width - 2 * frameWidth() - 2 * spacing();
    int rows = count() > 0 ? 1 : 0;
    int rowHeight = 0;
    int used = 0;
    for (int row = 0; row < count(); ++row) {
        const QSize size = sizeHintForIndex(model()->index(row, 0));
        rowHeight = std::max(rowHeight, size.height());
        if (used > 0 && used + size.width() + 2 * spacing() > room) {
            ++rows;
            used = 0;
        }
        used += size.width() + 2 * spacing();
    }
    return std::min(most, rows * (rowHeight + 2 * spacing()) + 2 * frameWidth() + 2 * spacing());
}

void TagDropShelf::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasFormat(ArticleListModel::mimeType())) event->acceptProposedAction();
    else event->ignore();
}

void TagDropShelf::dragMoveEvent(QDragMoveEvent* event) {
    QListWidget::dragMoveEvent(event);  // Scrolls when the drag nears an edge.
    QListWidgetItem* item = itemAt(event->position().toPoint());
    setCurrentItem(item);
    if (item != nullptr && event->mimeData()->hasFormat(ArticleListModel::mimeType())) {
        event->acceptProposedAction();
    } else {
        event->ignore();
    }
}

void TagDropShelf::dropEvent(QDropEvent* event) {
    const QListWidgetItem* item = itemAt(event->position().toPoint());
    const QVector<qint64> ids = articleIds(*event->mimeData());
    if (item == nullptr || ids.isEmpty()) {
        event->ignore();
        return;
    }
    event->acceptProposedAction();
    emit articlesDropped(ids, item->data(Qt::UserRole).toLongLong(), item->text());
}

void TagDropShelf::applyTheme() {
    const Theme& theme = themeOf(theme_);
    setStyleSheet(
        QStringLiteral(
            "QListWidget { background: %1; color: %3; border: none; border-top: 1px solid %2;"
            " outline: none; }"
            "QListWidget::item { padding: 5px 9px; border: 1px solid %2; border-radius: 6px; }"
            "QListWidget::item:selected { background: %4; color: %3; }")
            .arg(theme.surface.name(), theme.border.name(), theme.text.name(),
                 theme.selection.name()));
}

}  // namespace tide::ui
