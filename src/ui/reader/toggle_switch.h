// A labelled on/off switch.
#pragma once

#include <QAbstractButton>

namespace tide::ui {

class ThemeManager;

class ToggleSwitch : public QAbstractButton {
    Q_OBJECT

public:
    ToggleSwitch(const QString& text, const ThemeManager* theme, QWidget* parent = nullptr);

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    const ThemeManager* theme_;
};

}  // namespace tide::ui
