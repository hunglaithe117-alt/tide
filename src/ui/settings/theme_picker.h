// Three pictures of the window, one per theme, and a "follow the system" switch.
#pragma once

#include <QAbstractButton>
#include <QVector>
#include <QWidget>

#include "ui/theme.h"

namespace tide::services {
class SettingsStore;
}

namespace tide::ui {

class Switch;

class ThemePicker : public QWidget {
    Q_OBJECT

public:
    ThemePicker(services::SettingsStore* settings, const ThemeManager* theme,
                QWidget* parent = nullptr);

private:
    class Thumbnail;

    void refresh();

    services::SettingsStore* settings_;
    const ThemeManager* theme_;
    QVector<Thumbnail*> thumbnails_;
    Switch* followSystem_;
};

}  // namespace tide::ui
