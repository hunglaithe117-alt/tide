// Visual Rules Editor dialog (T6.3): ordered drag-reorderable rule list, condition tree & action
// builder, inline RuleCompiler validation, live RulePreviewer, JSON import/export, and Hidden
// Articles recovery drawer.
#pragma once

#include <QDialog>
#include <QHash>
#include <QString>
#include <QTimer>
#include <QVector>

#include <memory>

#include "core/types.h"
#include "services/rule_preview.h"
#include "storage/repositories/rule_repository.h"
#include "ui/app_context.h"
#include "ui/rules/rule_draft.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;

namespace tide::ui {

class HiddenArticlesDrawer;
class RuleActionsEditor;
class RuleTreeEditor;
class TabStrip;

class RulesEditor : public QDialog {
    Q_OBJECT

public:
    enum class PreviewMode { SelectedRuleOnly, AllRulesInOrder };

    static constexpr int kPreviewDebounceMs = 300;
    static constexpr int kMaxPreviewTitles = 10;

    explicit RulesEditor(const AppContext& context, QWidget* parent = nullptr);
    ~RulesEditor() override;

    int ruleCount() const { return static_cast<int>(rules_.size()); }
    int selectedRuleIndex() const;
    QVector<qint64> ruleOrderIds() const;

    RuleDraft currentDraft() const;
    void setCurrentDraft(const RuleDraft& draft);

    QString lastValidationError() const { return lastValidationError_; }
    QString previewSummaryText() const;
    const services::RulePreview& lastPreview() const { return lastPreview_; }
    QString readOnlyJsonText() const;

    void setPreviewMode(PreviewMode mode);
    PreviewMode previewMode() const { return previewMode_; }

    // Programmatic export/import for tests and file actions.
    QByteArray exportRulesJson() const;
    RuleImport importRulesJson(const QByteArray& json);

    // Toggle the embedded Hidden Articles / Unhide recovery drawer.
    void setShowHiddenDrawer(bool visible);
    bool isHiddenDrawerVisible() const;
    HiddenArticlesDrawer* hiddenDrawer() const { return hiddenDrawer_; }

public slots:
    void reload();
    void selectRuleAt(int index);
    void createNewRule();
    void duplicateSelectedRule();
    void deleteSelectedRule();
    void moveSelectedRuleUp();
    void moveSelectedRuleDown();
    void reorderRules(const QVector<qint64>& orderedIds);
    void saveCurrentRule();
    void revertCurrentRule();
    void requestPreviewNow();
    void exportToFileDialog();
    void importFromFileDialog();
    bool exportToFile(const QString& path);
    void importFromFile(const QString& path);

signals:
    void loaded();
    void rulesChanged();
    void ruleSaved(qint64 ruleId);
    void validationFailed(const QString& error);
    void previewUpdated(const tide::services::RulePreview& preview);
    void hiddenArticlesRestored(const QVector<qint64>& articleIds);

private:
    QWidget* buildLeftPane();
    QWidget* buildRightPane();
    void rebuildRuleList(qint64 keepRuleId = 0);
    QString ruleLabel(const RuleDraft& rule) const;
    void showMatchCounts();
    void orderFocusLater();
    void loadDraftIntoEditor(const RuleDraft& draft);
    void populateScopeTargets();
    void updateReadOnlyJson();
    void schedulePreview();
    void onPreviewReady(const services::RulePreview& preview);
    void onListReordered();
    void onRuleCheckChanged(QListWidgetItem* item);
    void clearValidationErrors();
    void showInlineError(const QString& message, const DraftErrorPlace* place = nullptr);
    QString scopeChipText(core::RuleScope scope, qint64 scopeId) const;
    RuleScopeNames scopeNames() const;
    void applyTheme();

    AppContext context_;
    std::unique_ptr<services::RulePreviewer> previewer_;

    QVector<RuleDraft> rules_;
    QVector<Folder> folders_;
    QVector<Feed> feeds_;
    QHash<qint64, QString> folderNames_;
    QHash<qint64, QString> feedTitles_;
    QHash<qint64, QString> feedUrls_;

    int currentIndex_ = -1;
    qint64 editingRuleId_ = 0;
    int editingPosition_ = 0;
    bool updatingUi_ = false;
    PreviewMode previewMode_ = PreviewMode::SelectedRuleOnly;
    QString lastValidationError_;
    services::RulePreview lastPreview_;
    QTimer previewDebounce_;

    // Left pane widgets.
    QListWidget* ruleList_ = nullptr;
    QPushButton* newButton_ = nullptr;
    QPushButton* duplicateButton_ = nullptr;
    QPushButton* deleteButton_ = nullptr;
    QPushButton* moveUpButton_ = nullptr;
    QPushButton* moveDownButton_ = nullptr;
    QPushButton* importButton_ = nullptr;
    QPushButton* exportButton_ = nullptr;
    QPushButton* hiddenToggleButton_ = nullptr;

    // Right pane widgets.
    QLineEdit* nameEdit_ = nullptr;
    QCheckBox* enabledCheck_ = nullptr;
    QComboBox* scopeCombo_ = nullptr;
    QComboBox* scopeTargetCombo_ = nullptr;
    QLabel* errorBanner_ = nullptr;
    TabStrip* editorTabs_ = nullptr;
    QStackedWidget* editorStack_ = nullptr;
    RuleTreeEditor* treeEditor_ = nullptr;
    RuleActionsEditor* actionsEditor_ = nullptr;
    QPlainTextEdit* jsonView_ = nullptr;

    QPushButton* saveButton_ = nullptr;
    QPushButton* revertButton_ = nullptr;

    // Live preview widgets.
    QCheckBox* previewAllCheck_ = nullptr;
    QPushButton* previewNowButton_ = nullptr;
    QLabel* previewSummaryLabel_ = nullptr;
    QListWidget* previewList_ = nullptr;

    // Hidden articles recovery drawer.
    HiddenArticlesDrawer* hiddenDrawer_ = nullptr;
};

using RulesEditorDialog = RulesEditor;

}  // namespace tide::ui
