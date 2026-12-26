// Add / edit dialog for a DashboardView card (feed, folder, tag, saved search, or smart view).
#pragma once

#include <QDialog>
#include <QString>

#include "services/dashboard_service.h"
#include "storage/repositories/dashboard_repository.h"

class QComboBox;
class QLineEdit;
class QPushButton;
class QSpinBox;

namespace tide::ui {

class ThemeManager;

class DashboardCardDialog : public QDialog {
    Q_OBJECT

public:
    explicit DashboardCardDialog(const services::DashboardSources& sources,
                                 const ThemeManager* theme = nullptr, QWidget* parent = nullptr);

    void loadFromWidget(const storage::DashboardWidget& widget);

    services::DashboardSource selectedSource() const;
    QString customTitle() const;
    int columnSpan() const;
    int maxItems() const;

private:
    void populateSourceCombo();

    services::DashboardSources sources_;
    QComboBox* kindCombo_ = nullptr;
    QComboBox* sourceCombo_ = nullptr;
    QLineEdit* titleEdit_ = nullptr;
    QSpinBox* spanSpin_ = nullptr;
    QSpinBox* maxItemsSpin_ = nullptr;
    QPushButton* okButton_ = nullptr;
};

}  // namespace tide::ui
