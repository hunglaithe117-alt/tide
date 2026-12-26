#include "ui/widgets/buttons.h"

#include <QPainter>

#include "ui/theme.h"

namespace tide::ui {
namespace {

constexpr int kIconButtonSide = 30;
constexpr int kRoundButtonSide = 44;

void paintFocusRing(QPainter* painter, const QRectF& rect, double radius, const QColor& color) {
    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(color, 2));
    painter->drawRoundedRect(rect.adjusted(1, 1, -1, -1), radius, radius);
}

}  // namespace

const Theme& themeOf(const ThemeManager* manager) {
    static const Theme fallback = Theme::light();
    return manager != nullptr ? manager->current() : fallback;
}

IconButton::IconButton(Icon icon, const QString& name, const ThemeManager* theme, QWidget* parent)
    : QAbstractButton(parent), icon_(icon), theme_(theme) {
    setName(name);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    setFocusPolicy(Qt::TabFocus);
    if (theme_ != nullptr) {
        connect(theme_, &ThemeManager::changed, this, qOverload<>(&QWidget::update));
    }
}

void IconButton::setIconKind(Icon icon) {
    icon_ = icon;
    update();
}

void IconButton::setName(const QString& name) {
    setToolTip(name);
    setAccessibleName(name);
}

void IconButton::setTint(const QColor& color) {
    tint_ = color;
    update();
}

void IconButton::setIconSizePx(int size) {
    iconSize_ = size;
    updateGeometry();
    update();
}

QSize IconButton::sizeHint() const {
    const int side = qMax(kIconButtonSide, iconSize_ + 12);
    return {side, side};
}

void IconButton::paintEvent(QPaintEvent*) {
    const Theme& theme = themeOf(theme_);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    if (isEnabled() && (underMouse() || isDown())) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(isDown() ? theme.selection : theme.raised);
        painter.drawRoundedRect(rect(), 7, 7);
    }
    QColor color = tint_.isValid() ? tint_ : isChecked() ? theme.accent : theme.muted;
    if (!isEnabled()) color.setAlphaF(0.4F);
    const double inset = (width() - iconSize_) / 2.0;
    paintIcon(&painter, icon_,
              QRectF(inset, (height() - iconSize_) / 2.0, iconSize_, iconSize_), color);
    if (hasFocus()) paintFocusRing(&painter, rect(), 7, theme.accent);
}

void IconButton::enterEvent(QEnterEvent* event) {
    QAbstractButton::enterEvent(event);
    update();
}

void IconButton::leaveEvent(QEvent* event) {
    QAbstractButton::leaveEvent(event);
    update();
}

RoundButton::RoundButton(Icon icon, const QString& name, const ThemeManager* theme, QWidget* parent)
    : QAbstractButton(parent), icon_(icon), theme_(theme) {
    setToolTip(name);
    setAccessibleName(name);
    setFixedSize(sizeHint());
    setFocusPolicy(Qt::TabFocus);
    if (theme_ != nullptr) {
        connect(theme_, &ThemeManager::changed, this, qOverload<>(&QWidget::update));
    }
}

QSize RoundButton::sizeHint() const {
    return {kRoundButtonSide, kRoundButtonSide};
}

void RoundButton::paintEvent(QPaintEvent*) {
    const Theme& theme = themeOf(theme_);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    QColor fill = theme.accent;
    if (!isEnabled()) fill.setAlphaF(0.4F);
    else if (isDown()) fill = fill.darker(115);
    painter.setPen(Qt::NoPen);
    painter.setBrush(fill);
    painter.drawEllipse(rect().adjusted(1, 1, -1, -1));
    paintIcon(&painter, icon_, QRectF(rect()).adjusted(12, 12, -12, -12), theme.onAccent);
    if (hasFocus()) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(theme.onAccent, 2));
        painter.drawEllipse(rect().adjusted(4, 4, -4, -4));
    }
}

}  // namespace tide::ui
