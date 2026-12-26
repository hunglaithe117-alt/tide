// Rules management window: list, edit, preview against recent articles, and unhide hidden posts.
#pragma once

#include <QDialog>
#include <QVector>

#include "storage/repositories/rule_repository.h"
#include "ui/app_context.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace tide::services {
class RulePreviewer;
struct RulePreview;
}

namespace tide::ui {

class RulesWindow : public QDialog {
    Q_OBJECT

public:
    explicit RulesWindow(const AppContext& context, QWidget* parent = nullptr);
    ~RulesWindow() override;

    void reload();

private:
    void onRuleSelected(int row);
    void onNewRule();
    void onSaveRule();
    void onDeleteRule();
    void onPreview();
    void onPreviewReady(const services::RulePreview& preview);
    void onUnhideAll();

    AppContext context_;
    QVector<storage::StoredRule> rules_;
    services::RulePreviewer* previewer_ = nullptr;

    QListWidget* list_ = nullptr;
    QLineEdit* nameEdit_ = nullptr;
    QCheckBox* enabledCheck_ = nullptr;
    QCheckBox* stopCheck_ = nullptr;
    QComboBox* fieldBox_ = nullptr;
    QComboBox* opBox_ = nullptr;
    QLineEdit* valueEdit_ = nullptr;
    QComboBox* actionBox_ = nullptr;
    QLineEdit* actionArgEdit_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    QListWidget* previewList_ = nullptr;
    QPushButton* saveBtn_ = nullptr;
    QPushButton* deleteBtn_ = nullptr;
    QPushButton* unhideBtn_ = nullptr;
    qint64 editingId_ = 0;
};

}  // namespace tide::ui
