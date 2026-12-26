#include "ui/sidebar/sidebar_delegate.h"

#include <QFont>
#include <QFontMetrics>
#include <QIcon>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>

#include "ui/theme.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/icon.h"

namespace tide::ui {
namespace {

constexpr int kSectionRowHeight = 26;
constexpr int kItemRowHeight = 28;
constexpr int kRowInsetX = 6;
constexpr int kRowRadius = 6;
constexpr int kIconSize = 16;
constexpr int kTagDotDiameter = 9;
constexpr int kErrorBadgeSize = 14;
constexpr int kGap = 8;
constexpr int kBadgeHeight = 18;
constexpr int kBadgePadX = 6;
constexpr int kBadgeMinWidth = 22;

Icon smartViewIcon(SidebarModel::SmartView view) {
    switch (view) {
    case SidebarModel::SmartView::All:
        return Icon::Newspaper;
    case SidebarModel::SmartView::Unread:
        return Icon::Unread;
    case SidebarModel::SmartView::Today:
        return Icon::Clock;
    case SidebarModel::SmartView::Starred:
        return Icon::Star;
    case SidebarModel::SmartView::Briefing:
        return Icon::Sparkle;
    case SidebarModel::SmartView::Dashboard:
        return Icon::Chart;
    case SidebarModel::SmartView::Count:
        return Icon::Home;
    }
    return Icon::Home;
}

}  // namespace

SidebarDelegate::SidebarDelegate(const ThemeManager* theme, QObject* parent)
    : QStyledItemDelegate(parent), theme_(theme) {}

QColor SidebarDelegate::errorBadgeColor(SidebarModel::ErrorState state, const Theme& theme) {
    switch (state) {
    case SidebarModel::ErrorState::Disabled:
        return theme.danger;
    case SidebarModel::ErrorState::Warning:
        return theme.isDark ? QColor(245, 158, 11) : QColor(217, 119, 6);
    case SidebarModel::ErrorState::None:
        return {};
    }
    return {};
}

QSize SidebarDelegate::sizeHint(const QStyleOptionViewItem& option,
                                const QModelIndex& index) const {
    const auto kind =
        static_cast<SidebarModel::NodeKind>(index.data(SidebarModel::NodeKindRole).toInt());
    const int height =
        kind == SidebarModel::NodeKind::Section ? kSectionRowHeight : kItemRowHeight;
    return {option.rect.width() > 0 ? option.rect.width() : 200, height};
}

void SidebarDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option,
                            const QModelIndex& index) const {
    const Theme& theme = themeOf(theme_);
    const auto kind =
        static_cast<SidebarModel::NodeKind>(index.data(SidebarModel::NodeKindRole).toInt());

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);

    const QRect fullRect = option.rect;
    const QRect pillRect = fullRect.adjusted(kRowInsetX, 1, -kRowInsetX, -1);
    const bool selected = (option.state & QStyle::State_Selected) != 0;
    const bool hovered = (option.state & QStyle::State_MouseOver) != 0;
    const bool focused = (option.state & QStyle::State_HasFocus) != 0;

    if (kind == SidebarModel::NodeKind::Section) {
        QFont font = option.font;
        font.setPointSizeF(std::max(10.0, font.pointSizeF() - 2.0));
        font.setWeight(QFont::DemiBold);
        painter->setFont(font);
        painter->setPen(theme.muted);
        const QString title = index.data(Qt::DisplayRole).toString().toUpper();
        const QRect textRect = fullRect.adjusted(kRowInsetX + 4, 4, -kRowInsetX - 4, -2);
        painter->drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft,
                          QFontMetrics(font).elidedText(title, Qt::ElideRight, textRect.width()));
        painter->restore();
        return;
    }

    if (selected || hovered) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(selected ? theme.selection : theme.raised);
        painter->drawRoundedRect(pillRect, kRowRadius, kRowRadius);
    }
    if (focused && selected) {
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(theme.accent, 1.5));
        painter->drawRoundedRect(QRectF(pillRect).adjusted(0.75, 0.75, -0.75, -0.75), kRowRadius,
                                 kRowRadius);
    }

    int left = pillRect.left() + kGap;
    int right = pillRect.right() - kGap;

    // 1. Leading icon / favicon / tag color dot.
    const int iconTop = pillRect.top() + (pillRect.height() - kIconSize) / 2;
    const QRectF iconRect(left, iconTop, kIconSize, kIconSize);
    switch (kind) {
    case SidebarModel::NodeKind::SmartView: {
        const auto view =
            static_cast<SidebarModel::SmartView>(index.data(SidebarModel::SmartViewRole).toInt());
        QColor color = selected ? theme.accent : theme.muted;
        if (view == SidebarModel::SmartView::Starred && selected) color = theme.star;
        paintIcon(painter, smartViewIcon(view), iconRect, color);
        break;
    }
    case SidebarModel::NodeKind::SavedSearch:
        paintIcon(painter, Icon::Search, iconRect, selected ? theme.accent : theme.muted);
        break;
    case SidebarModel::NodeKind::Folder:
        paintIcon(painter, Icon::Folder, iconRect, selected ? theme.accent : theme.muted);
        break;
    case SidebarModel::NodeKind::Feed: {
        const QIcon icon = qvariant_cast<QIcon>(index.data(Qt::DecorationRole));
        if (!icon.isNull()) {
            QPainterPath clip;
            clip.addRoundedRect(iconRect, 3.0, 3.0);
            painter->save();
            painter->setClipPath(clip);
            icon.paint(painter, iconRect.toRect(), Qt::AlignCenter);
            painter->restore();
        } else {
            paintIcon(painter, Icon::Feeds, iconRect, theme.muted);
        }
        break;
    }
    case SidebarModel::NodeKind::Tag: {
        const QColor parsed = qvariant_cast<QColor>(index.data(SidebarModel::TagColorRole));
        const QColor dotColor = parsed.isValid() ? parsed : theme.accent;
        const double dotX = iconRect.center().x() - kTagDotDiameter / 2.0;
        const double dotY = iconRect.center().y() - kTagDotDiameter / 2.0;
        painter->setPen(Qt::NoPen);
        painter->setBrush(dotColor);
        painter->drawEllipse(QRectF(dotX, dotY, kTagDotDiameter, kTagDotDiameter));
        break;
    }
    case SidebarModel::NodeKind::Section:
        break;
    }
    left += kIconSize + kGap;

    // 2. Right-aligned unread badge pill.
    const int unreadCount = index.data(SidebarModel::UnreadCountRole).toInt();
    if (unreadCount > 0) {
        QFont badgeFont = option.font;
        badgeFont.setPointSizeF(std::max(10.0, badgeFont.pointSizeF() - 2.0));
        badgeFont.setWeight(QFont::DemiBold);
        const QString countText = QString::number(unreadCount);
        const QFontMetrics badgeMetrics(badgeFont);
        const int badgeWidth =
            std::max(kBadgeMinWidth, badgeMetrics.horizontalAdvance(countText) + kBadgePadX * 2);
        const int badgeTop = pillRect.top() + (pillRect.height() - kBadgeHeight) / 2;
        const QRect badgeRect(right - badgeWidth, badgeTop, badgeWidth, kBadgeHeight);

        QColor badgeBg = selected ? theme.accent : theme.raised;
        if (selected) badgeBg.setAlphaF(0.18F);
        painter->setPen(Qt::NoPen);
        painter->setBrush(badgeBg);
        painter->drawRoundedRect(badgeRect, kBadgeHeight / 2.0, kBadgeHeight / 2.0);

        painter->setFont(badgeFont);
        painter->setPen(selected ? theme.text : theme.fresh);
        painter->drawText(badgeRect, Qt::AlignCenter, countText);
        right = badgeRect.left() - 6;
    }

    // 3. Feed error/disabled badge (amber for Warning, red for Disabled).
    if (kind == SidebarModel::NodeKind::Feed) {
        const auto errState = static_cast<SidebarModel::ErrorState>(
            index.data(SidebarModel::ErrorStateRole).toInt());
        if (errState != SidebarModel::ErrorState::None) {
            const QColor badgeColor = errorBadgeColor(errState, theme);
            const int errTop = pillRect.top() + (pillRect.height() - kErrorBadgeSize) / 2;
            const QRectF errRect(right - kErrorBadgeSize, errTop, kErrorBadgeSize, kErrorBadgeSize);
            paintIcon(painter, Icon::Warning, errRect, badgeColor);
            right = static_cast<int>(errRect.left()) - 6;
        }
    }

    // 4. Title text.
    const int textWidth = std::max(0, right - left);
    if (textWidth > 0) {
        QFont titleFont = option.font;
        if (selected || unreadCount > 0) titleFont.setWeight(QFont::Medium);
        painter->setFont(titleFont);

        const bool isDisabledFeed =
            kind == SidebarModel::NodeKind::Feed
            && static_cast<SidebarModel::ErrorState>(
                   index.data(SidebarModel::ErrorStateRole).toInt())
                   == SidebarModel::ErrorState::Disabled;
        painter->setPen(isDisabledFeed ? theme.muted : theme.text);

        const QString title = index.data(Qt::DisplayRole).toString();
        const QString elided = QFontMetrics(titleFont).elidedText(title, Qt::ElideRight, textWidth);
        const QRect textRect(left, pillRect.top(), textWidth, pillRect.height());
        painter->drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, elided);
    }

    painter->restore();
}

}  // namespace tide::ui
