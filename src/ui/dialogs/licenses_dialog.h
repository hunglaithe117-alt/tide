// About -> Third-Party Licenses dialog (LGPLv3 Qt relinking notice + MIT/Apache-2.0/BSL-1.0).
#pragma once

#include <QDialog>
#include <QString>

class QLabel;
class QPlainTextEdit;
class QPushButton;

namespace tide::ui {

class ThemeManager;

class LicensesDialog : public QDialog {
    Q_OBJECT

public:
    explicit LicensesDialog(const ThemeManager* theme = nullptr, QWidget* parent = nullptr);

    QString versionSummary() const;
    QString licenseText() const;

private:
    void applyTheme();

    const ThemeManager* theme_ = nullptr;
    QLabel* headerLabel_ = nullptr;
    QLabel* versionLabel_ = nullptr;
    QPlainTextEdit* textView_ = nullptr;
    QPushButton* copyButton_ = nullptr;
    QPushButton* closeButton_ = nullptr;
};

}  // namespace tide::ui
