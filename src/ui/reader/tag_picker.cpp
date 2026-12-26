#include "ui/reader/tag_picker.h"

#include <QGuiApplication>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QScreen>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#include "services/article_actions.h"
#include "storage/repositories/tag_repository.h"
#include "storage/storage_engine.h"
#include "ui/sidebar/sidebar_model.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {
constexpr int kNewTag = -1;
constexpr int kWidth = 240;
constexpr int kVisibleRows = 7;

// The check mark is drawn only, so what a screen reader says carries the state too.
void setAttached(QListWidgetItem* item, bool attached) {
    item->setCheckState(attached ? Qt::Checked : Qt::Unchecked);
    item->setData(Qt::AccessibleTextRole,
                  (attached ? TagPicker::tr("%1, added") : TagPicker::tr("%1, not added"))
                      .arg(item->text()));
}
}  // namespace

TagPicker::TagPicker(storage::StorageEngine& engine, services::ArticleActions& actions,
                     const ThemeManager* theme, QWidget* parent)
    : QFrame(parent, Qt::Popup), engine_(engine), actions_(actions), theme_(theme),
      field_(new QLineEdit(this)), list_(new QListWidget(this)) {
    setAccessibleName(tr("Tags"));
    field_->setPlaceholderText(tr("Find or create a tag"));
    field_->setAccessibleName(tr("Find or create a tag"));
    list_->setAccessibleName(tr("Tags"));
    list_->setFocusPolicy(Qt::NoFocus);  // Arrow keys reach it through the field.
    list_->setFrameShape(QFrame::NoFrame);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->addWidget(field_);
    layout->addWidget(list_);
    setFixedWidth(kWidth);

    field_->installEventFilter(this);
    connect(field_, &QLineEdit::textChanged, this, &TagPicker::filter);
    connect(list_, &QListWidget::itemClicked, this, &TagPicker::activate);
    if (theme_ != nullptr) connect(theme_, &ThemeManager::changed, this, &TagPicker::applyTheme);
    applyTheme();
}

void TagPicker::openFor(qint64 articleId, const QPoint& anchor) {
    articleId_ = articleId;
    anchor_ = anchor;
    using Loaded = std::pair<QVector<Tag>, QVector<Tag>>;
    engine_
        .submit(storage::StoragePriority::Interactive,
                [articleId](storage::StorageContext& context) {
                    Loaded loaded;
                    storage::TagRepository tags(context.db);
                    if (!tags.list(&loaded.first)) {
                        tags.tagsForArticle(articleId, &loaded.second);
                    }
                    return loaded;
                })
        .then(this, [this, generation = ++generation_](const Loaded& loaded) {
            if (generation != generation_) return;
            QSet<qint64> attached;
            for (const Tag& tag : loaded.second) attached.insert(tag.id);
            onLoaded(loaded.first, attached);
        });
}

void TagPicker::onLoaded(const QVector<Tag>& tags, const QSet<qint64>& attached) {
    tags_ = tags;
    attached_ = attached;
    // The article's own tags first, each group in alphabetical order.
    std::stable_partition(tags_.begin(), tags_.end(),
                          [&](const Tag& tag) { return attached_.contains(tag.id); });
    field_->clear();
    filter();
    adjustSize();
    show();  // The height is final only once the styled children are shown.
    QPoint corner(anchor_.x() - width() / 2, anchor_.y() - height());
    if (const QScreen* screen = QGuiApplication::screenAt(anchor_)) {
        const QRect area = screen->availableGeometry();
        corner.setX(std::clamp(corner.x(), area.left(), std::max(area.left(), area.right() - width())));
        if (corner.y() < area.top()) corner.setY(anchor_.y());
    }
    move(corner);
    field_->setFocus();
    emit opened();
}

void TagPicker::filter() {
    const QString typed = field_->text().simplified();
    list_->clear();
    bool exact = false;
    for (const Tag& tag : std::as_const(tags_)) {
        if (!tag.name.contains(typed, Qt::CaseInsensitive)) continue;
        exact = exact || tag.name.compare(typed, Qt::CaseInsensitive) == 0;
        auto* item = new QListWidgetItem(tag.name, list_);
        item->setData(Qt::UserRole, tag.id);
        // Not user-checkable: a click anywhere on the row toggles it once, in activate().
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        setAttached(item, attached_.contains(tag.id));
        const QColor color = SidebarModel::parseTagColor(tag.color);
        if (color.isValid()) item->setIcon(SidebarModel::tagDotIcon(color));
    }
    if (!typed.isEmpty() && !exact) {
        auto* item = new QListWidgetItem(tr("Create \"%1\"").arg(typed), list_);
        item->setData(Qt::UserRole, kNewTag);
    }
    list_->setCurrentRow(0);
    const int row = std::max(24, list_->sizeHintForRow(0));
    list_->setFixedHeight(row * std::clamp(list_->count(), 1, kVisibleRows) + 6);
    adjustSize();
}

void TagPicker::activate(QListWidgetItem* item) {
    if (item == nullptr) return;
    const qint64 id = item->data(Qt::UserRole).toLongLong();
    if (id == kNewTag) {
        actions_.addTagNamed({articleId_}, field_->text().simplified());
        hide();
        return;
    }
    if (attached_.remove(id)) {
        actions_.removeTag({articleId_}, id);
        setAttached(item, false);
    } else {
        attached_.insert(id);
        actions_.addTag({articleId_}, id);
        setAttached(item, true);
    }
}

bool TagPicker::eventFilter(QObject* watched, QEvent* event) {
    if (watched == field_ && event->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Down || key == Qt::Key_Up) {
            const int step = key == Qt::Key_Down ? 1 : -1;
            const int last = std::max(0, list_->count() - 1);
            list_->setCurrentRow(std::clamp(list_->currentRow() + step, 0, last));
            return true;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            activate(list_->currentItem());
            return true;
        }
    }
    return QFrame::eventFilter(watched, event);
}

void TagPicker::applyTheme() {
    const Theme& theme = themeOf(theme_);
    setStyleSheet(QStringLiteral(
                      "tide--ui--TagPicker { background: %1; border: 1px solid %2; }"
                      "QListWidget { background: %1; color: %3; border: none; outline: none; }"
                      "QListWidget::item { padding: 4px 6px; border-radius: 5px; }"
                      "QListWidget::item:selected { background: %4; color: %3; }")
                      .arg(theme.surface.name(), theme.border.name(), theme.text.name(),
                           theme.selection.name()));
}

}  // namespace tide::ui
