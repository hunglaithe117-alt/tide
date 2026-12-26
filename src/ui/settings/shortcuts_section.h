// Remappable keyboard shortcuts section of Settings, with duplicate-binding rejection.
#pragma once

#include <QHash>
#include <QString>

#include "ui/settings/form.h"

class QKeySequenceEdit;
class QLabel;

namespace tide::services {
class SettingsStore;
}

namespace tide::ui {

class ShortcutsSection : public SettingsColumn {
    Q_OBJECT

public:
    ShortcutsSection(services::SettingsStore& settings, const ThemeManager* theme,
                     QWidget* parent = nullptr);

private:
    void applyBinding(const QString& commandId, QKeySequenceEdit* edit);
    void resetDefaults();
    void reloadFromStore();

    services::SettingsStore& settings_;
    const ThemeManager* theme_;
    QHash<QString, QKeySequenceEdit*> edits_;
    QLabel* errorLabel_ = nullptr;
};

}  // namespace tide::ui
