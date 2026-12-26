#include "ui/reader/toggle_switch.h"

#include <QPainter>

#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {
constexpr int kTrackWidth = 34;
constexpr int kTrackHeight = 20;
constexpr int kGap = 8;
constexpr int kPadding = 5;
}  // namespace

ToggleSwitch::ToggleSwitch(const QString& text, const ThemeManager* theme, QWidget* parent)
    : QAbstractButton(parent), theme_(theme) {
    setText(text);
    setCheckable(true);
    setFocusPolicy(Qt::TabFocus);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    if (theme_ != nullptr) {
        connect(theme_, &ThemeManager::changed, this, qOverload<>(&QWidget::update));
    }
}

QSize ToggleSwitch::sizeHint() const {
    return {fontMetrics().horizontalAdvance(text()) + kGap + kTrackWidth + 2 * kPadding,
            kTrackHeight + 2 * kPadding};
}

void ToggleSwitch::paintEvent(QPaintEvent*) {
    const Theme& theme = themeOf(theme_);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    if (!isEnabled()) painter.setOpacity(0.45);
    const QRectF track(width() - kPadding - kTrackWidth, (height() - kTrackHeight) / 2.0,
                       kTrackWidth, kTrackHeight);
    painter.setPen(isEnabled() || isChecked() ? theme.text : theme.muted);
    painter.drawText(QRectF(kPadding, 0, track.left() - kGap - kPadding, height()),
                     Qt::AlignVCenter | Qt::AlignRight, text());
    painter.setPen(Qt::NoPen);
    painter.setBrush(isChecked() ? theme.accent : theme.dimmed);
    painter.drawRoundedRect(track, kTrackHeight / 2.0, kTrackHeight / 2.0);
    const double knob = kTrackHeight - 6;
    painter.setBrush(isChecked() ? theme.onAccent : theme.surface);
    painter.drawEllipse(QRectF(isChecked() ? track.right() - knob - 3 : track.left() + 3,
                               track.top() + 3, knob, knob));
    if (hasFocus()) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(theme.accent, 2));
        painter.drawRoundedRect(rect().adjusted(1, 1, -1, -1), 7, 7);
    }
}

}  // namespace tide::ui
