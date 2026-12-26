// Small buttons drawn from Tide's icons: a flat icon button and the round accent button.
#pragma once

#include <QAbstractButton>

#include "ui/widgets/icon.h"

namespace tide::ui {

class ThemeManager;
struct Theme;

// The current theme, or the light one when a widget was built without a manager (tests).
const Theme& themeOf(const ThemeManager* manager);

// A flat icon. A checked button is drawn in the accent colour. `name` is the tooltip and what
// VoiceOver reads.
class IconButton : public QAbstractButton {
    Q_OBJECT

public:
    IconButton(Icon icon, const QString& name, const ThemeManager* theme,
               QWidget* parent = nullptr);

    void setIconKind(Icon icon);
    Icon iconKind() const { return icon_; }
    void setName(const QString& name);
    // Overrides the muted/accent colours, for example a star in Theme::star. Invalid resets.
    void setTint(const QColor& color);
    void setIconSizePx(int size);

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    Icon icon_;
    const ThemeManager* theme_;
    QColor tint_;
    int iconSize_ = 18;
};

// The floating accent circle at the bottom right of a list.
class RoundButton : public QAbstractButton {
    Q_OBJECT

public:
    RoundButton(Icon icon, const QString& name, const ThemeManager* theme,
                QWidget* parent = nullptr);

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    Icon icon_;
    const ThemeManager* theme_;
};

}  // namespace tide::ui
