// Custom painting for SidebarView rows: section headers, themed icons, cached favicons,
// tag color dots, amber/red feed health badges, and right-aligned unread count pills.
#pragma once

#include <QColor>
#include <QStyledItemDelegate>

#include "ui/sidebar/sidebar_model.h"

namespace tide::ui {

struct Theme;
class ThemeManager;

class SidebarDelegate : public QStyledItemDelegate {
    Q_OBJECT

public:
    explicit SidebarDelegate(const ThemeManager* theme, QObject* parent = nullptr);

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;

    // Amber for Warning (errorCount >= 2), red (theme.danger) for Disabled.
    static QColor errorBadgeColor(SidebarModel::ErrorState state, const Theme& theme);

private:
    const ThemeManager* theme_;
};

}  // namespace tide::ui
