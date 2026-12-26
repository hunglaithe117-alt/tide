#include "ui/views/briefing_view.h"

#include <QComboBox>
#include <QDateTime>
#include <QEvent>
#include <QFont>
#include <QFrame>
#include <QFuture>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLayoutItem>
#include <QLocale>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#include "services/article_actions.h"
#include "storage/storage_engine.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/state_view.h"
#include "ui/widgets/tab_strip.h"

namespace tide::ui {
namespace {

void clearLayout(QLayout* layout) {
    while (layout->count() > 0) {
        QLayoutItem* item = layout->takeAt(0);
        if (QWidget* widget = item->widget()) widget->deleteLater();
        if (QLayout* child = item->layout()) clearLayout(child);
        delete item;
    }
}

int windowToIndex(services::BriefingWindow window) {
    switch (window) {
    case services::BriefingWindow::Today: return 0;
    case services::BriefingWindow::Last24Hours: return 1;
    case services::BriefingWindow::Last7Days: return 2;
    }
    return 0;
}

services::BriefingWindow indexToWindow(int index) {
    if (index == 1) return services::BriefingWindow::Last24Hours;
    if (index == 2) return services::BriefingWindow::Last7Days;
    return services::BriefingWindow::Today;
}

}  // namespace

BriefingView::BriefingView(const AppContext& context, services::BriefingService::Clock clock,
                           QWidget* parent)
    : QWidget(parent), context_(context) {
    setFocusPolicy(Qt::StrongFocus);
    setAccessibleName(tr("Briefing"));

    if (!clock && context_.briefing != nullptr) {
        service_ = context_.briefing;
    } else if (context_.engine != nullptr) {
        ownedService_ = std::make_unique<services::BriefingService>(*context_.engine,
                                                                    std::move(clock), this);
        service_ = ownedService_.get();
    }
    if (service_ != nullptr) {
        connect(service_, &services::BriefingService::changed, this, &BriefingView::reload);
    }

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 12, 16, 12);
    root->setSpacing(10);

    // Header row.
    auto* header = new QHBoxLayout;
    auto* titleCol = new QVBoxLayout;
    titleCol->setSpacing(2);
    titleLabel_ = new QLabel(tr("Briefing"), this);
    QFont titleFont = titleLabel_->font();
    titleFont.setPointSize(titleFont.pointSize() + 4);
    titleFont.setBold(true);
    titleLabel_->setFont(titleFont);
    summaryLabel_ = new QLabel(this);
    summaryLabel_->setObjectName(QStringLiteral("briefing.summary"));
    titleCol->addWidget(titleLabel_);
    titleCol->addWidget(summaryLabel_);
    header->addLayout(titleCol, 1);

    groupingCombo_ = new QComboBox(this);
    groupingCombo_->setObjectName(QStringLiteral("briefing.grouping"));
    groupingCombo_->setAccessibleName(tr("Group posts by"));
    groupingCombo_->addItem(tr("By Folder & Feed"),
                            static_cast<int>(services::BriefingGrouping::FolderAndFeed));
    groupingCombo_->addItem(tr("By Tag"), static_cast<int>(services::BriefingGrouping::Tag));
    connect(groupingCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        grouping_ = static_cast<services::BriefingGrouping>(groupingCombo_->currentData().toInt());
        reload();
    });
    header->addWidget(groupingCombo_);

    refreshButton_ = new QPushButton(tr("Refresh"), this);
    refreshButton_->setAutoDefault(false);
    connect(refreshButton_, &QPushButton::clicked, this, &BriefingView::reload);
    header->addWidget(refreshButton_);
    root->addLayout(header);

    windowTabs_ = new TabStrip(context_.theme, this);
    windowTabs_->setObjectName(QStringLiteral("briefing.window_tabs"));
    windowTabs_->addTab(tr("Today"));
    windowTabs_->addTab(tr("Last 24 Hours"));
    windowTabs_->addTab(tr("Last 7 Days"));
    connect(windowTabs_, &TabStrip::currentChanged, this, [this](int index) {
        window_ = indexToWindow(index);
        reload();
    });
    root->addWidget(windowTabs_);

    stack_ = new QStackedWidget(this);
    stateView_ = new StateView(context_.theme, this);
    connect(stateView_, &StateView::actionTriggered, this, &BriefingView::reload);
    stack_->addWidget(stateView_);

    scrollArea_ = new QScrollArea(this);
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setFrameShape(QFrame::NoFrame);
    contentHost_ = new QWidget(scrollArea_);
    contentLayout_ = new QVBoxLayout(contentHost_);
    contentLayout_->setContentsMargins(0, 4, 0, 12);
    contentLayout_->setSpacing(12);
    scrollArea_->setWidget(contentHost_);
    stack_->addWidget(scrollArea_);
    root->addWidget(stack_, 1);

    loadCollapsedState();

    if (context_.theme != nullptr) {
        connect(context_.theme, &ThemeManager::changed, this, &BriefingView::applyTheme);
    }
    applyTheme();
    reload();
}

BriefingView::~BriefingView() = default;

void BriefingView::setWindow(services::BriefingWindow window) {
    if (window_ == window) return;
    window_ = window;
    windowTabs_->setCurrentIndex(windowToIndex(window));
    reload();
}

void BriefingView::setGrouping(services::BriefingGrouping grouping) {
    if (grouping_ == grouping) return;
    grouping_ = grouping;
    const QSignalBlocker blocker(groupingCombo_);
    const int idx = groupingCombo_->findData(static_cast<int>(grouping));
    if (idx >= 0) groupingCombo_->setCurrentIndex(idx);
    reload();
}

void BriefingView::setStatePrefix(const QString& prefix) {
    statePrefix_ = prefix.isEmpty() ? QStringLiteral("briefing/collapsed") : prefix;
    loadCollapsedState();
    renderBriefing();
}

bool BriefingView::isGroupCollapsed(const QString& groupKey) const {
    return collapsedGroups_.contains(groupKey);
}

void BriefingView::setGroupCollapsed(const QString& groupKey, bool collapsed) {
    if (collapsed) {
        collapsedGroups_.insert(groupKey);
    } else {
        collapsedGroups_.remove(groupKey);
    }
    saveCollapsedState(groupKey, collapsed);

    if (QWidget* body = groupBodies_.value(groupKey)) {
        body->setVisible(!collapsed);
    }
    if (QPushButton* toggle = groupToggles_.value(groupKey)) {
        toggle->setText(collapsed ? QStringLiteral("▸") : QStringLiteral("▾"));
    }
    if (collapsed && focusedRow_ >= 0 && !isRowNavigable(focusedRow_)) {
        focusedRow_ = -1;
    }
}

void BriefingView::reload() {
    if (!service_) {
        stateView_->setState(StateView::State::Empty, tr("No briefing available"),
                             tr("Connect a storage engine to build your briefing."));
        stack_->setCurrentWidget(stateView_);
        return;
    }

    if (briefing_.sections.isEmpty()) {
        stateView_->setState(StateView::State::Loading, tr("Building briefing…"));
        stack_->setCurrentWidget(stateView_);
    }

    const quint64 generation = ++loadGeneration_;
    service_->build(window_, grouping_)
        .then(this, [this, generation](QFuture<services::Briefing> future) {
            if (generation != loadGeneration_) return;
            if (future.resultCount() == 0) return;
            briefing_ = future.result();
            renderBriefing();
            emit briefingLoaded(briefing_);
        });
}

void BriefingView::markGroupRead(const QString& groupKey) {
    const QVector<qint64> ids = groupArticleIds_.value(groupKey);
    if (ids.isEmpty()) return;
    if (context_.articleActions != nullptr) {
        context_.articleActions->markRead(ids, true);
    }
    emit markGroupReadRequested(ids);
}

void BriefingView::keyPressEvent(QKeyEvent* event) {
    if (handleNavigationKey(event)) return;
    QWidget::keyPressEvent(event);
}

bool BriefingView::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::KeyPress) {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (handleNavigationKey(keyEvent)) return true;
    }
    return QWidget::eventFilter(watched, event);
}

bool BriefingView::isRowNavigable(int index) const {
    if (index < 0 || index >= static_cast<int>(articleButtonGroupKeys_.size())) return false;
    return !collapsedGroups_.contains(articleButtonGroupKeys_.at(index));
}

int BriefingView::nextNavigableRow(int from, int step) const {
    const int count = static_cast<int>(articleButtons_.size());
    if (count == 0 || step == 0) return -1;
    int idx = from + step;
    if (from < 0) idx = (step > 0) ? 0 : (count - 1);
    while (idx >= 0 && idx < count) {
        if (isRowNavigable(idx)) return idx;
        idx += step;
    }
    return -1;
}

bool BriefingView::handleNavigationKey(QKeyEvent* event) {
    if (articleButtons_.isEmpty()) return false;
    switch (event->key()) {
    case Qt::Key_Down:
    case Qt::Key_J: {
        const int next = nextNavigableRow(focusedRow_, 1);
        if (next >= 0) focusArticleRow(next);
        event->accept();
        return true;
    }
    case Qt::Key_Up:
    case Qt::Key_K: {
        const int prev = nextNavigableRow(focusedRow_, -1);
        if (prev >= 0) focusArticleRow(prev);
        event->accept();
        return true;
    }
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_O:
        if (isRowNavigable(focusedRow_)) {
            const qint64 id = articleButtonIds_.at(focusedRow_);
            if (context_.articleActions != nullptr) context_.articleActions->markOpened(id);
            emit articleActivated(id);
            event->accept();
            return true;
        }
        break;
    default:
        break;
    }
    return false;
}

void BriefingView::renderBriefing() {
    groupArticleIds_.clear();
    groupBodies_.clear();
    groupToggles_.clear();
    articleButtons_.clear();
    articleButtonIds_.clear();
    articleButtonGroupKeys_.clear();
    focusedRow_ = -1;
    clearLayout(contentLayout_);

    if (!briefing_.error.isEmpty()) {
        summaryLabel_->clear();
        stateView_->setState(StateView::State::Error, tr("Could not load briefing"),
                             briefing_.error, tr("Try Again"));
        stack_->setCurrentWidget(stateView_);
        return;
    }

    if (briefing_.sections.isEmpty()) {
        summaryLabel_->setText(tr("0 articles"));
        stateView_->setState(StateView::State::Empty, tr("All caught up"),
                             tr("No new articles arrived in this time window."));
        stack_->setCurrentWidget(stateView_);
        return;
    }

    QString summary =
        tr("%1 article(s) · %2 unread").arg(briefing_.articleCount).arg(briefing_.unreadCount);
    if (briefing_.truncated) {
        summary += tr(" · Showing newest %1").arg(services::kMaxBriefingArticles);
    }
    summaryLabel_->setText(summary);

    const Theme& theme = themeOf(context_.theme);
    const QLocale locale;

    for (const services::BriefingSection& section : std::as_const(briefing_.sections)) {
        const QString sectionTitle =
            !section.title.isEmpty()
                ? section.title
                : (section.key == QLatin1String("unfiled") ? tr("Unfiled") : QString());
        if (!sectionTitle.isEmpty()) {
            auto* secLabel = new QLabel(sectionTitle, contentHost_);
            QFont f = secLabel->font();
            f.setBold(true);
            f.setPointSize(f.pointSize() + 1);
            secLabel->setFont(f);
            secLabel->setStyleSheet(
                QStringLiteral("QLabel { color: %1; padding-top: 4px; }").arg(theme.muted.name()));
            contentLayout_->addWidget(secLabel);
        }

        for (const services::BriefingGroup& group : section.groups) {
            groupArticleIds_.insert(group.key, group.articleIds());
            const bool collapsed = collapsedGroups_.contains(group.key);

            auto* card = new QFrame(contentHost_);
            card->setObjectName(QStringLiteral("briefing.group.") + group.key);
            card->setFrameShape(QFrame::StyledPanel);
            card->setStyleSheet(
                QStringLiteral("QFrame { background: %1; border: 1px solid %2; border-radius: 8px; }")
                    .arg(theme.surface.name(), theme.border.name()));
            auto* cardLayout = new QVBoxLayout(card);
            cardLayout->setContentsMargins(10, 8, 10, 8);
            cardLayout->setSpacing(6);

            auto* groupHeader = new QHBoxLayout;
            auto* toggleBtn = new QPushButton(collapsed ? QStringLiteral("▸") : QStringLiteral("▾"),
                                              card);
            toggleBtn->setFixedWidth(26);
            toggleBtn->setProperty("compact", true);
            toggleBtn->setFlat(true);
            toggleBtn->setAutoDefault(false);
            toggleBtn->setAccessibleName(tr("Toggle %1").arg(group.title));
            const QString key = group.key;
            connect(toggleBtn, &QPushButton::clicked, this, [this, key] {
                setGroupCollapsed(key, !isGroupCollapsed(key));
            });
            groupToggles_.insert(key, toggleBtn);

            auto* groupTitle = new QLabel(group.title, card);
            QFont gf = groupTitle->font();
            gf.setBold(true);
            groupTitle->setFont(gf);
            groupTitle->setStyleSheet(QStringLiteral("QLabel { border: none; color: %1; }")
                                          .arg(theme.text.name()));

            auto* countBadge = new QLabel(
                tr("%1 unread / %2 total").arg(group.unread).arg(static_cast<int>(group.items.size())),
                card);
            countBadge->setStyleSheet(
                QStringLiteral("QLabel { border: none; color: %1; }")
                    .arg(group.unread > 0 ? theme.fresh.name() : theme.muted.name()));

            auto* markReadBtn = new QPushButton(tr("Mark Group Read"), card);
            markReadBtn->setObjectName(QStringLiteral("briefing.mark_read.") + key);
            markReadBtn->setAutoDefault(false);
            markReadBtn->setEnabled(group.unread > 0);
            connect(markReadBtn, &QPushButton::clicked, this,
                    [this, key] { markGroupRead(key); });

            groupHeader->addWidget(toggleBtn);
            groupHeader->addWidget(groupTitle);
            groupHeader->addWidget(countBadge);
            groupHeader->addStretch();
            groupHeader->addWidget(markReadBtn);
            cardLayout->addLayout(groupHeader);

            auto* body = new QWidget(card);
            auto* bodyLayout = new QVBoxLayout(body);
            bodyLayout->setContentsMargins(20, 0, 0, 0);
            bodyLayout->setSpacing(4);
            body->setVisible(!collapsed);
            groupBodies_.insert(key, body);

            for (const ArticleListItem& item : group.items) {
                QString prefix;
                if (item.isStarred) prefix += QStringLiteral("★ ");
                if (item.hasTags) prefix += QStringLiteral("# ");
                const QString title = item.title.isEmpty() ? tr("(Untitled)") : item.title;
                const QString when =
                    item.publishedAt > 0
                        ? locale.toString(QDateTime::fromSecsSinceEpoch(item.publishedAt),
                                          QLocale::ShortFormat)
                        : QString();
                const QString label =
                    when.isEmpty() ? (prefix + title)
                                   : QStringLiteral("%1%2  ·  %3").arg(prefix, title, when);

                auto* rowBtn = new QPushButton(label, body);
                rowBtn->setFlat(true);
                rowBtn->setAutoDefault(false);
                rowBtn->setCursor(Qt::PointingHandCursor);
                rowBtn->setStyleSheet(
                    QStringLiteral("QPushButton { text-align: left; padding: 4px 6px; "
                                   "border-radius: 4px; color: %1; font-weight: %2; }"
                                   "QPushButton:hover, QPushButton:focus { background: %3; }")
                        .arg(item.isRead ? theme.dimmed.name() : theme.text.name(),
                             item.isRead ? QStringLiteral("normal") : QStringLiteral("600"),
                             theme.raised.name()));
                const qint64 articleId = item.id;
                const int buttonIdx = static_cast<int>(articleButtons_.size());
                connect(rowBtn, &QPushButton::clicked, this, [this, articleId, buttonIdx] {
                    focusedRow_ = buttonIdx;
                    if (context_.articleActions != nullptr) {
                        context_.articleActions->markOpened(articleId);
                    }
                    emit articleActivated(articleId);
                });
                rowBtn->installEventFilter(this);
                articleButtons_.append(rowBtn);
                articleButtonIds_.append(articleId);
                articleButtonGroupKeys_.append(key);
                bodyLayout->addWidget(rowBtn);
            }

            cardLayout->addWidget(body);
            contentLayout_->addWidget(card);
        }
    }

    contentLayout_->addStretch(1);
    stack_->setCurrentWidget(scrollArea_);
}

void BriefingView::loadCollapsedState() {
    collapsedGroups_.clear();
    QSettings settings;
    settings.beginGroup(statePrefix_);
    const QStringList keys = settings.childKeys();
    for (const QString& encoded : keys) {
        if (settings.value(encoded, false).toBool()) {
            collapsedGroups_.insert(QUrl::fromPercentEncoding(encoded.toLatin1()));
        }
    }
    settings.endGroup();
}

void BriefingView::saveCollapsedState(const QString& groupKey, bool collapsed) {
    QSettings settings;
    settings.beginGroup(statePrefix_);
    const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(groupKey));
    if (collapsed) {
        settings.setValue(encoded, true);
    } else {
        settings.remove(encoded);
    }
    settings.endGroup();
}

void BriefingView::focusArticleRow(int index) {
    if (!isRowNavigable(index)) return;
    focusedRow_ = index;
    QPushButton* button = articleButtons_.at(index);
    button->setFocus();
    scrollArea_->ensureWidgetVisible(button);
}

void BriefingView::applyTheme() {
    const Theme& theme = themeOf(context_.theme);
    summaryLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(theme.muted.name()));
    if (!briefing_.sections.isEmpty()) renderBriefing();
}

}  // namespace tide::ui
