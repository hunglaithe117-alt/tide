// About Tide and Third-Party Licenses section of Settings.
#pragma once

#include "ui/settings/form.h"

namespace tide::ui {

class AboutSection : public SettingsColumn {
    Q_OBJECT

public:
    explicit AboutSection(const ThemeManager* theme, QWidget* parent = nullptr);
};

}  // namespace tide::ui
