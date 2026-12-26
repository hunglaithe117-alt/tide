#include "ui/views/dashboard_view.h"

#include <QApplication>
#include <QDateTime>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFont>
#include <QFuture>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayoutItem>
#include <QLocale>
#include <QMimeData>
#include <QMouseEvent>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#include "services/article_actions.h"
#include "services/fetch_scheduler.h"
#include "storage/storage_engine.h"
#include "ui/theme.h"
#include "ui/views/dashboard_card_dialog.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/state_view.h"

namespace tide::ui {
namespace {

void clearLayout(QLayout* layout) {
    while (layout->count() > 0) {
        QLayoutItem* item = layout->takeAt(0);
        if (QWidget* widget = item->widget()) widget->deleteLater();
        delete item;
    }
}

}  // namespace

// ---- DashboardCardWidget

DashboardCardWidget::DashboardCardWidget(const services::DashboardCard& card,
                                         const ThemeManager* theme, QWidget* parent)
    : QFrame(parent), card_(card), theme_(theme) {
    setObjectName(QStringLiteral("dashboard.card.%1").arg(card.widget.id));
    setFrameShape(QFrame::StyledPanel);
    setAcceptDrops(true);

    const Theme& palette = themeOf(theme_);
    setStyleSheet(
        QStringLiteral("tide--ui--DashboardCardWidget { background: %1; border: 1px solid %2; "
                       "border-radius: 8px; }")
            .arg(palette.surface.name(), palette.border.name()));

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(6);

    // Card header.
    auto* header = new QHBoxLayout;
    header->setSpacing(6);

    auto* dragHandle = new QLabel(QStringLiteral("⋮⋮"), this);
    dragHandle->setToolTip(tr("Drag to reorder"));
    dragHandle->setStyleSheet(
        QStringLiteral("QLabel { color: %1; border: none; }").arg(palette.muted.name()));
    header->addWidget(dragHandle);

    auto* titleLabel = new QLabel(card.title.isEmpty() ? tr("Untitled") : card.title, this);
    titleLabel->setObjectName(QStringLiteral("dashboard.card.title"));
    QFont tf = titleLabel->font();
    tf.setBold(true);
    titleLabel->setFont(tf);
    titleLabel->setStyleSheet(
        QStringLiteral("QLabel { color: %1; border: none; }").arg(palette.text.name()));
    header->addWidget(titleLabel, 1);

    if (card.sourceExists && card.unreadCount > 0) {
        auto* badge = new QLabel(QString::number(card.unreadCount), this);
        badge->setObjectName(QStringLiteral("dashboard.card.unread"));
        badge->setStyleSheet(
            QStringLiteral("QLabel { background: %1; color: %2; border-radius: 9px; "
                           "padding: 1px 7px; font-weight: 600; }")
                .arg(palette.fresh.name(), palette.onAccent.name()));
        header->addWidget(badge);
    }

    auto* refreshBtn = new QPushButton(tr("↻"), this);
    refreshBtn->setToolTip(tr("Refresh"));
    refreshBtn->setAccessibleName(tr("Refresh widget"));
    refreshBtn->setFixedWidth(26);
    refreshBtn->setProperty("compact", true);
    refreshBtn->setFlat(true);
    refreshBtn->setAutoDefault(false);
    refreshBtn->setEnabled(card.sourceExists);
    connect(refreshBtn, &QPushButton::clicked, this,
            [this] { emit refreshRequested(card_.widget.id); });
    header->addWidget(refreshBtn);

    auto* markReadBtn = new QPushButton(tr("✓"), this);
    markReadBtn->setToolTip(tr("Mark all read"));
    markReadBtn->setAccessibleName(tr("Mark all read"));
    markReadBtn->setFixedWidth(26);
    markReadBtn->setProperty("compact", true);
    markReadBtn->setFlat(true);
    markReadBtn->setAutoDefault(false);
    markReadBtn->setEnabled(card.sourceExists && card.unreadCount > 0);
    connect(markReadBtn, &QPushButton::clicked, this,
            [this] { emit markReadRequested(card_.widget.id); });
    header->addWidget(markReadBtn);

    auto* editBtn = new QPushButton(tr("Edit"), this);
    editBtn->setFlat(true);
    editBtn->setAutoDefault(false);
    connect(editBtn, &QPushButton::clicked, this,
            [this] { emit editRequested(card_.widget.id); });
    header->addWidget(editBtn);

    auto* removeBtn = new QPushButton(tr("×"), this);
    removeBtn->setToolTip(tr("Remove widget"));
    removeBtn->setAccessibleName(tr("Remove widget"));
    removeBtn->setFixedWidth(26);
    removeBtn->setProperty("compact", true);
    removeBtn->setFlat(true);
    removeBtn->setAutoDefault(false);
    connect(removeBtn, &QPushButton::clicked, this,
            [this] { emit removeRequested(card_.widget.id); });
    header->addWidget(removeBtn);

    layout->addLayout(header);

    // Card body.
    if (!card.sourceExists) {
        missingLabel_ = new QLabel(tr("Source no longer exists."), this);
        missingLabel_->setObjectName(QStringLiteral("dashboard.card.missing"));
        missingLabel_->setWordWrap(true);
        missingLabel_->setStyleSheet(
            QStringLiteral("QLabel { color: %1; border: none; padding: 6px 0; }")
                .arg(palette.danger.name()));
        layout->addWidget(missingLabel_);

        auto* removeMissingBtn = new QPushButton(tr("Remove Widget"), this);
        removeMissingBtn->setAutoDefault(false);
        connect(removeMissingBtn, &QPushButton::clicked, this,
                [this] { emit removeRequested(card_.widget.id); });
        layout->addWidget(removeMissingBtn, 0, Qt::AlignLeft);
    } else if (card.items.isEmpty()) {
        auto* emptyLabel = new QLabel(tr("No articles yet."), this);
        emptyLabel->setStyleSheet(
            QStringLiteral("QLabel { color: %1; border: none; padding: 6px 0; }")
                .arg(palette.muted.name()));
        layout->addWidget(emptyLabel);
    } else {
        const QLocale locale;
        for (const ArticleListItem& item : card.items) {
            const QString prefix = item.isStarred ? QStringLiteral("★ ") : QString();
            const QString title = item.title.isEmpty() ? tr("(Untitled)") : item.title;
            const QString when =
                item.publishedAt > 0
                    ? locale.toString(QDateTime::fromSecsSinceEpoch(item.publishedAt),
                                      QLocale::ShortFormat)
                    : QString();
            const QString text =
                when.isEmpty() ? (prefix + title)
                               : QStringLiteral("%1%2  ·  %3").arg(prefix, title, when);

            auto* rowBtn = new QPushButton(text, this);
            rowBtn->setFlat(true);
            rowBtn->setAutoDefault(false);
            rowBtn->setCursor(Qt::PointingHandCursor);
            rowBtn->setStyleSheet(
                QStringLiteral("QPushButton { text-align: left; padding: 3px 4px; "
                               "border-radius: 4px; color: %1; font-weight: %2; }"
                               "QPushButton:hover { background: %3; }")
                    .arg(item.isRead ? palette.dimmed.name() : palette.text.name(),
                         item.isRead ? QStringLiteral("normal") : QStringLiteral("600"),
                         palette.raised.name()));
            const qint64 articleId = item.id;
            connect(rowBtn, &QPushButton::clicked, this,
                    [this, articleId] { emit articleActivated(articleId); });
            layout->addWidget(rowBtn);
        }
    }

    layout->addStretch(1);
}

QString DashboardCardWidget::missingSourceText() const {
    return missingLabel_ != nullptr ? missingLabel_->text() : QString();
}

void DashboardCardWidget::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        dragStartPos_ = event->pos();
    }
    QFrame::mousePressEvent(event);
}

void DashboardCardWidget::mouseMoveEvent(QMouseEvent* event) {
    if ((event->buttons() & Qt::LeftButton) != 0
        && (event->pos() - dragStartPos_).manhattanLength() >= QApplication::startDragDistance()) {
        auto* drag = new QDrag(this);
        auto* mime = new QMimeData;
        mime->setData(QString::fromLatin1(kDragMimeType), QByteArray::number(card_.widget.id));
        drag->setMimeData(mime);
        drag->exec(Qt::MoveAction);
        return;
    }
    QFrame::mouseMoveEvent(event);
}

void DashboardCardWidget::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasFormat(QString::fromLatin1(kDragMimeType))) {
        event->acceptProposedAction();
    }
}

void DashboardCardWidget::dropEvent(QDropEvent* event) {
    const QByteArray payload = event->mimeData()->data(QString::fromLatin1(kDragMimeType));
    bool ok = false;
    const qint64 draggedId = payload.toLongLong(&ok);
    if (ok && draggedId > 0 && draggedId != card_.widget.id) {
        event->acceptProposedAction();
        emit reorderDropped(draggedId, card_.widget.id);
    }
}

// ---- DashboardView

DashboardView::DashboardView(const AppContext& context, services::DashboardService::Clock clock,
                             QWidget* parent)
    : QWidget(parent), context_(context) {
    setAccessibleName(tr("Dashboard"));

    if (!clock && context_.dashboard != nullptr) {
        service_ = context_.dashboard;
    } else if (context_.engine != nullptr) {
        ownedService_ = std::make_unique<services::DashboardService>(*context_.engine,
                                                                     std::move(clock), this);
        service_ = ownedService_.get();
    }
    if (service_ != nullptr) {
        connect(service_, &services::DashboardService::changed, this, &DashboardView::reload);
    }

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 12, 16, 12);
    root->setSpacing(10);

    auto* header = new QHBoxLayout;
    titleLabel_ = new QLabel(tr("Dashboard"), this);
    QFont titleFont = titleLabel_->font();
    titleFont.setPointSize(titleFont.pointSize() + 4);
    titleFont.setBold(true);
    titleLabel_->setFont(titleFont);
    header->addWidget(titleLabel_, 1);

    addButton_ = new QPushButton(tr("Add Widget"), this);
    addButton_->setObjectName(QStringLiteral("dashboard.add"));
    addButton_->setAutoDefault(false);
    connect(addButton_, &QPushButton::clicked, this, &DashboardView::openAddCardDialog);
    header->addWidget(addButton_);

    refreshAllButton_ = new QPushButton(tr("Refresh All"), this);
    refreshAllButton_->setObjectName(QStringLiteral("dashboard.refresh_all"));
    refreshAllButton_->setAutoDefault(false);
    connect(refreshAllButton_, &QPushButton::clicked, this, &DashboardView::refreshAll);
    header->addWidget(refreshAllButton_);
    root->addLayout(header);

    errorBanner_ = new QLabel(this);
    errorBanner_->setWordWrap(true);
    errorBanner_->hide();
    root->addWidget(errorBanner_);

    stack_ = new QStackedWidget(this);
    stateView_ = new StateView(context_.theme, this);
    connect(stateView_, &StateView::actionTriggered, this, &DashboardView::openAddCardDialog);
    stack_->addWidget(stateView_);

    scrollArea_ = new QScrollArea(this);
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setFrameShape(QFrame::NoFrame);
    gridHost_ = new QWidget(scrollArea_);
    gridLayout_ = new QGridLayout(gridHost_);
    gridLayout_->setContentsMargins(0, 4, 0, 12);
    gridLayout_->setSpacing(12);
    scrollArea_->setWidget(gridHost_);
    stack_->addWidget(scrollArea_);
    root->addWidget(stack_, 1);

    if (context_.theme != nullptr) {
        connect(context_.theme, &ThemeManager::changed, this, &DashboardView::applyTheme);
    }
    applyTheme();
    reload();
}

DashboardView::~DashboardView() = default;

void DashboardView::reload() {
    if (!service_) {
        stateView_->setState(StateView::State::Empty, tr("Dashboard unavailable"),
                             tr("Connect a storage engine to load dashboard widgets."));
        stack_->setCurrentWidget(stateView_);
        return;
    }

    const quint64 generation = ++loadGeneration_;
    service_->load().then(this, [this, generation](QFuture<services::DashboardSnapshot> future) {
        if (generation != loadGeneration_) return;
        if (future.resultCount() == 0) return;
        snapshot_ = future.result();
        gridColumns_ = columnsForWidth(width() > 0 ? width() : 960);
        rebuildGrid();
        emit snapshotLoaded(snapshot_);
    });
}

void DashboardView::openAddCardDialog() {
    if (service_ == nullptr) return;
    service_->sources().then(this, [this](QFuture<services::DashboardSources> future) {
        if (future.resultCount() == 0) return;
        QPointer<DashboardView> guard(this);
        DashboardCardDialog dialog(future.result(), context_.theme, this);
        if (dialog.exec() == QDialog::Accepted && guard) {
            addCard(dialog.selectedSource(), dialog.customTitle(), dialog.columnSpan(),
                    dialog.maxItems());
        }
    });
}

void DashboardView::openEditCardDialog(qint64 widgetId) {
    if (service_ == nullptr) return;
    const services::DashboardCard* card = findCard(widgetId);
    if (card == nullptr) return;
    const storage::DashboardWidget existing = card->widget;

    service_->sources().then(this, [this, existing](QFuture<services::DashboardSources> future) {
        if (future.resultCount() == 0) return;
        QPointer<DashboardView> guard(this);
        DashboardCardDialog dialog(future.result(), context_.theme, this);
        dialog.loadFromWidget(existing);
        if (dialog.exec() == QDialog::Accepted && guard) {
            storage::DashboardWidget updated = existing;
            const services::DashboardSource source = dialog.selectedSource();
            updated.kind = source.kind;
            updated.configJson = source.toJson();
            updated.title = dialog.customTitle();
            updated.columnSpan = dialog.columnSpan();
            updated.maxItems = dialog.maxItems();
            service_->update(updated).then(this, [this](QFuture<QString> res) {
                if (res.resultCount() > 0 && !res.result().isEmpty()) {
                    errorBanner_->setText(res.result());
                    errorBanner_->show();
                } else {
                    errorBanner_->hide();
                }
            });
        }
    });
}

void DashboardView::addCard(const services::DashboardSource& source, const QString& title,
                            int columnSpan, int maxItems) {
    if (service_ == nullptr) return;
    service_->add(source, title, columnSpan, maxItems)
        .then(this, [this](QFuture<QString> future) {
            if (future.resultCount() == 0) return;
            const QString error = future.result();
            if (!error.isEmpty()) {
                errorBanner_->setText(error);
                errorBanner_->show();
                return;
            }
            errorBanner_->hide();
        });
}

void DashboardView::removeCard(qint64 widgetId) {
    if (service_ == nullptr) return;
    service_->remove(widgetId).then(this, [this](QFuture<QString> future) {
        if (future.resultCount() == 0) return;
        const QString error = future.result();
        if (!error.isEmpty()) {
            errorBanner_->setText(error);
            errorBanner_->show();
            return;
        }
        errorBanner_->hide();
    });
}

void DashboardView::reorderCards(const QVector<qint64>& widgetIds) {
    if (service_ == nullptr || widgetIds.isEmpty()) return;
    service_->reorder(widgetIds).then(this, [this](QFuture<QString> future) {
        if (future.resultCount() == 0) return;
        const QString error = future.result();
        if (!error.isEmpty()) {
            errorBanner_->setText(error);
            errorBanner_->show();
            return;
        }
        errorBanner_->hide();
    });
}

void DashboardView::markCardRead(qint64 widgetId) {
    if (!service_) return;
    const services::DashboardCard* card = findCard(widgetId);
    if (card == nullptr || !card->sourceExists) return;

    service_->unreadIds(card->widget)
        .then(this, [this](QFuture<QVector<qint64>> future) {
            if (future.resultCount() == 0) return;
            const QVector<qint64> ids = future.result();
            if (ids.isEmpty()) return;
            if (context_.articleActions != nullptr) {
                context_.articleActions->markRead(ids, true);
            }
            emit markCardReadRequested(ids);
        });
}

void DashboardView::refreshCard(qint64 widgetId) {
    const services::DashboardCard* card = findCard(widgetId);
    if (card == nullptr || !card->sourceExists) return;
    if (card->widget.kind == storage::DashboardWidgetKind::Folder && card->feedIds.isEmpty()) {
        reload();
        return;
    }
    if (context_.scheduler != nullptr) {
        if (card->feedIds.isEmpty()) {
            context_.scheduler->refreshAll();
        } else {
            context_.scheduler->refresh(card->feedIds);
        }
    }
    emit refreshFeedsRequested(card->feedIds);
}

void DashboardView::refreshAll() {
    if (context_.scheduler != nullptr) context_.scheduler->refreshAll();
    emit refreshFeedsRequested({});
    reload();
}

void DashboardView::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    const int nextCols = columnsForWidth(event->size().width());
    if (nextCols != gridColumns_) {
        gridColumns_ = nextCols;
        if (!snapshot_.cards.isEmpty()) rebuildGrid();
    }
}

int DashboardView::columnsForWidth(int width) const {
    if (width >= 900) return 3;
    if (width >= 560) return 2;
    return 1;
}

void DashboardView::rebuildGrid() {
    cardWidgets_.clear();
    placedSpans_.clear();
    const int prevRows = std::max(gridLayout_->rowCount(), lastStretchRow_ + 1);
    for (int r = 0; r < prevRows; ++r) gridLayout_->setRowStretch(r, 0);
    lastStretchRow_ = -1;
    clearLayout(gridLayout_);

    if (!snapshot_.error.isEmpty()) {
        stateView_->setState(StateView::State::Error, tr("Could not load dashboard"),
                             snapshot_.error, tr("Add Widget"));
        stack_->setCurrentWidget(stateView_);
        return;
    }

    if (snapshot_.cards.isEmpty()) {
        stateView_->setState(StateView::State::Empty, tr("Your dashboard is empty"),
                             tr("Add cards for your favorite feeds, folders, tags, or saved "
                                "searches."),
                             tr("Add Widget"));
        stack_->setCurrentWidget(stateView_);
        return;
    }

    const int cols = std::max(1, gridColumns_);
    for (int c = 0; c < storage::kMaxDashboardColumnSpan; ++c) {
        gridLayout_->setColumnStretch(c, c < cols ? 1 : 0);
    }

    int row = 0;
    int col = 0;
    for (const services::DashboardCard& card : std::as_const(snapshot_.cards)) {
        const int span = std::clamp(card.widget.columnSpan, 1, cols);
        if (col + span > cols) {
            ++row;
            col = 0;
        }
        auto* widget = new DashboardCardWidget(card, context_.theme, gridHost_);
        connect(widget, &DashboardCardWidget::articleActivated, this, [this](qint64 articleId) {
            if (context_.articleActions != nullptr) context_.articleActions->markOpened(articleId);
            emit articleActivated(articleId);
        });
        connect(widget, &DashboardCardWidget::refreshRequested, this, &DashboardView::refreshCard);
        connect(widget, &DashboardCardWidget::markReadRequested, this,
                &DashboardView::markCardRead);
        connect(widget, &DashboardCardWidget::editRequested, this,
                &DashboardView::openEditCardDialog);
        connect(widget, &DashboardCardWidget::removeRequested, this, &DashboardView::removeCard);
        connect(widget, &DashboardCardWidget::reorderDropped, this,
                &DashboardView::handleReorderDrop);

        gridLayout_->addWidget(widget, row, col, 1, span);
        cardWidgets_.insert(card.widget.id, widget);
        placedSpans_.insert(card.widget.id, span);

        col += span;
        if (col >= cols) {
            ++row;
            col = 0;
        }
    }

    lastStretchRow_ = row + 1;
    gridLayout_->setRowStretch(lastStretchRow_, 1);
    stack_->setCurrentWidget(scrollArea_);
}

void DashboardView::handleReorderDrop(qint64 draggedId, qint64 targetId) {
    QVector<qint64> ids;
    ids.reserve(snapshot_.cards.size());
    for (const services::DashboardCard& card : std::as_const(snapshot_.cards)) {
        ids.append(card.widget.id);
    }
    const qsizetype from = ids.indexOf(draggedId);
    const qsizetype to = ids.indexOf(targetId);
    if (from < 0 || to < 0 || from == to) return;
    ids.move(from, to);
    reorderCards(ids);
}

const services::DashboardCard* DashboardView::findCard(qint64 widgetId) const {
    for (const services::DashboardCard& card : snapshot_.cards) {
        if (card.widget.id == widgetId) return &card;
    }
    return nullptr;
}

void DashboardView::applyTheme() {
    const Theme& theme = themeOf(context_.theme);
    errorBanner_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(theme.danger.name()));
    if (!snapshot_.cards.isEmpty()) rebuildGrid();
}

}  // namespace tide::ui
