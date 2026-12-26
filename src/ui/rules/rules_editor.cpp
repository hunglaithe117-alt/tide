#include "ui/rules/rules_editor.h"

#include <QAbstractItemModel>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QFuture>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStringList>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <utility>

#include "core/rule_compiler.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/rule_repository.h"
#include "storage/repositories/transaction.h"
#include "storage/storage_engine.h"
#include "ui/rules/hidden_articles_drawer.h"
#include "ui/rules/rule_actions_editor.h"
#include "ui/rules/rule_tree_editor.h"
#include "ui/theme.h"
#include "ui/widgets/accessibility.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/tab_strip.h"

namespace tide::ui {
namespace {

struct LoadedRulesState {
    QVector<storage::StoredRule> rules;
    QVector<Folder> folders;
    QVector<Feed> feeds;
    QString error;
};

QString folderBreadcrumb(const QHash<qint64, Folder>& byId, qint64 id) {
    QStringList parts;
    qint64 current = id;
    for (int depth = 0; depth < core::kMaxFolderDepth && byId.contains(current); ++depth) {
        const Folder& folder = byId.value(current);
        parts.prepend(folder.name);
        if (!folder.parentId) break;
        current = *folder.parentId;
    }
    return parts.join(QStringLiteral(" / "));
}

QString formatOutcomeActions(const core::RuleOutcome& outcome) {
    QStringList parts;
    if (outcome.markRead) parts << RulesEditor::tr("Mark read");
    if (outcome.star) parts << RulesEditor::tr("Star");
    if (outcome.hide) parts << RulesEditor::tr("Hide");
    if (outcome.notify) parts << RulesEditor::tr("Notify");
    QStringList tags(outcome.tagsToAdd.cbegin(), outcome.tagsToAdd.cend());
    std::sort(tags.begin(), tags.end());
    for (const QString& tag : std::as_const(tags)) {
        parts << RulesEditor::tr("Tag: %1").arg(tag);
    }
    for (const QString& key : outcome.webhookTargetKeys) {
        parts << RulesEditor::tr("Webhook: %1").arg(key);
    }
    return parts.isEmpty() ? RulesEditor::tr("Match (stop)") : parts.join(QStringLiteral(", "));
}

// QListWidget internal drag-and-drop uses insertRows+removeRows rather than moveRows, so
// QAbstractItemModel::rowsMoved is not reliably emitted on user drops. Invoke a callback right
// after QListWidget::dropEvent completes so rule order is always persisted.
class ReorderableRuleList final : public QListWidget {
public:
    explicit ReorderableRuleList(std::function<void()> onDropped, QWidget* parent = nullptr)
        : QListWidget(parent), onDropped_(std::move(onDropped)) {}

protected:
    void dropEvent(QDropEvent* event) override {
        QListWidget::dropEvent(event);
        if (onDropped_) onDropped_();
    }

private:
    std::function<void()> onDropped_;
};

RuleDraft makeBlankDraft(int position = 0) {
    RuleDraft draft;
    draft.name = RulesEditor::tr("New Rule");
    draft.enabled = true;
    draft.scope = core::RuleScope::All;
    draft.position = position;
    draft.match = DraftNode::group(
        DraftNode::Kind::All,
        {DraftNode::condition(QStringLiteral("title"), QStringLiteral("contains"), {})});
    draft.actions = {DraftAction{QStringLiteral("mark_read"), {}}};
    return draft;
}

}  // namespace

RulesEditor::RulesEditor(const AppContext& context, QWidget* parent)
    : QDialog(parent), context_(context) {
    setWindowTitle(tr("Rules"));
    setMinimumSize(940, 640);

    if (context_.engine != nullptr) {
        previewer_ = std::make_unique<services::RulePreviewer>(*context_.engine, this);
        connect(previewer_.get(), &services::RulePreviewer::ready, this,
                &RulesEditor::onPreviewReady);
    }

    previewDebounce_.setSingleShot(true);
    previewDebounce_.setInterval(kPreviewDebounceMs);
    connect(&previewDebounce_, &QTimer::timeout, this, &RulesEditor::requestPreviewNow);

    auto* root = new QVBoxLayout(this);
    root->setSpacing(8);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    splitter->addWidget(buildLeftPane());
    splitter->addWidget(buildRightPane());
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);

    hiddenDrawer_ = new HiddenArticlesDrawer(context_, this);
    hiddenDrawer_->setObjectName(QStringLiteral("rules.hidden_drawer"));
    hiddenDrawer_->setMaximumHeight(200);
    hiddenDrawer_->hide();
    connect(hiddenDrawer_, &HiddenArticlesDrawer::unhidden, this,
            &RulesEditor::hiddenArticlesRestored);
    root->addWidget(hiddenDrawer_);

    if (context_.theme != nullptr) {
        connect(context_.theme, &ThemeManager::changed, this, &RulesEditor::applyTheme);
    }
    if (context_.activity != nullptr) {
        connect(context_.activity, &IngestActivity::changed, this, &RulesEditor::showMatchCounts);
    }
    applyTheme();
    orderFocusByLayout(this);
    reload();
}

RulesEditor::~RulesEditor() {
    previewDebounce_.stop();
    if (previewer_) previewer_->cancel();
}

QWidget* RulesEditor::buildLeftPane() {
    auto* pane = new QWidget(this);
    auto* layout = new QVBoxLayout(pane);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    auto* topBar = new QHBoxLayout;
    newButton_ = new QPushButton(tr("New Rule"), pane);
    newButton_->setObjectName(QStringLiteral("rules.new"));
    newButton_->setAutoDefault(false);
    connect(newButton_, &QPushButton::clicked, this, &RulesEditor::createNewRule);

    duplicateButton_ = new QPushButton(tr("Duplicate"), pane);
    duplicateButton_->setObjectName(QStringLiteral("rules.duplicate"));
    duplicateButton_->setAutoDefault(false);
    connect(duplicateButton_, &QPushButton::clicked, this, &RulesEditor::duplicateSelectedRule);

    deleteButton_ = new QPushButton(tr("Delete"), pane);
    deleteButton_->setObjectName(QStringLiteral("rules.delete"));
    deleteButton_->setAutoDefault(false);
    connect(deleteButton_, &QPushButton::clicked, this, &RulesEditor::deleteSelectedRule);

    topBar->addWidget(newButton_);
    topBar->addWidget(duplicateButton_);
    topBar->addWidget(deleteButton_);
    layout->addLayout(topBar);

    ruleList_ = new ReorderableRuleList([this] { onListReordered(); }, pane);
    ruleList_->setObjectName(QStringLiteral("rules.list"));
    ruleList_->setAccessibleName(tr("Rules"));
    ruleList_->setDragDropMode(QAbstractItemView::InternalMove);
    ruleList_->setDefaultDropAction(Qt::MoveAction);
    connect(ruleList_, &QListWidget::currentRowChanged, this, &RulesEditor::selectRuleAt);
    connect(ruleList_, &QListWidget::itemChanged, this, &RulesEditor::onRuleCheckChanged);
    connect(ruleList_->model(), &QAbstractItemModel::rowsMoved, this,
            &RulesEditor::onListReordered);
    layout->addWidget(ruleList_, 1);

    auto* orderBar = new QHBoxLayout;
    moveUpButton_ = new QPushButton(tr("Move Up"), pane);
    moveUpButton_->setAutoDefault(false);
    connect(moveUpButton_, &QPushButton::clicked, this, &RulesEditor::moveSelectedRuleUp);
    moveDownButton_ = new QPushButton(tr("Move Down"), pane);
    moveDownButton_->setAutoDefault(false);
    connect(moveDownButton_, &QPushButton::clicked, this, &RulesEditor::moveSelectedRuleDown);
    orderBar->addWidget(moveUpButton_);
    orderBar->addWidget(moveDownButton_);
    layout->addLayout(orderBar);

    auto* ioBar = new QHBoxLayout;
    importButton_ = new QPushButton(tr("Import…"), pane);
    importButton_->setObjectName(QStringLiteral("rules.import"));
    importButton_->setAutoDefault(false);
    connect(importButton_, &QPushButton::clicked, this, &RulesEditor::importFromFileDialog);

    exportButton_ = new QPushButton(tr("Export…"), pane);
    exportButton_->setObjectName(QStringLiteral("rules.export"));
    exportButton_->setAutoDefault(false);
    connect(exportButton_, &QPushButton::clicked, this, &RulesEditor::exportToFileDialog);

    hiddenToggleButton_ = new QPushButton(tr("Show Hidden"), pane);
    hiddenToggleButton_->setObjectName(QStringLiteral("rules.show_hidden"));
    hiddenToggleButton_->setCheckable(true);
    hiddenToggleButton_->setAutoDefault(false);
    connect(hiddenToggleButton_, &QPushButton::toggled, this, &RulesEditor::setShowHiddenDrawer);

    ioBar->addWidget(importButton_);
    ioBar->addWidget(exportButton_);
    ioBar->addWidget(hiddenToggleButton_);
    layout->addLayout(ioBar);

    return pane;
}

QWidget* RulesEditor::buildRightPane() {
    auto* pane = new QWidget(this);
    auto* layout = new QVBoxLayout(pane);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    auto* metaForm = new QFormLayout;
    metaForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    auto* nameRow = new QHBoxLayout;
    nameEdit_ = new QLineEdit(pane);
    nameEdit_->setObjectName(QStringLiteral("rules.name"));
    nameEdit_->setPlaceholderText(tr("Rule name"));
    nameEdit_->setAccessibleName(tr("Rule name"));
    enabledCheck_ = new QCheckBox(tr("Enabled"), pane);
    enabledCheck_->setObjectName(QStringLiteral("rules.enabled"));
    enabledCheck_->setChecked(true);
    connect(nameEdit_, &QLineEdit::textEdited, this, [this](const QString&) {
        updateReadOnlyJson();
    });
    connect(enabledCheck_, &QCheckBox::toggled, this, [this](bool) { updateReadOnlyJson(); });
    nameRow->addWidget(nameEdit_, 1);
    nameRow->addWidget(enabledCheck_);
    metaForm->addRow(tr("Name:"), nameRow);

    auto* scopeRow = new QHBoxLayout;
    scopeCombo_ = new QComboBox(pane);
    scopeCombo_->setObjectName(QStringLiteral("rules.scope"));
    scopeCombo_->setAccessibleName(tr("Applies to"));
    scopeCombo_->addItem(tr("All feeds"), static_cast<int>(core::RuleScope::All));
    scopeCombo_->addItem(tr("Folder"), static_cast<int>(core::RuleScope::Folder));
    scopeCombo_->addItem(tr("Feed"), static_cast<int>(core::RuleScope::Feed));
    scopeTargetCombo_ = new QComboBox(pane);
    scopeTargetCombo_->setObjectName(QStringLiteral("rules.scope_target"));
    scopeTargetCombo_->setAccessibleName(tr("Folder or feed"));
    scopeTargetCombo_->setVisible(false);
    connect(scopeCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        populateScopeTargets();
        updateReadOnlyJson();
        schedulePreview();
    });
    connect(scopeTargetCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        updateReadOnlyJson();
        schedulePreview();
    });
    scopeRow->addWidget(scopeCombo_);
    scopeRow->addWidget(scopeTargetCombo_, 1);
    metaForm->addRow(tr("Applies to:"), scopeRow);
    layout->addLayout(metaForm);

    errorBanner_ = new QLabel(pane);
    errorBanner_->setObjectName(QStringLiteral("rules.error"));
    errorBanner_->setWordWrap(true);
    errorBanner_->hide();
    layout->addWidget(errorBanner_);

    editorTabs_ = new TabStrip(context_.theme, pane);
    editorTabs_->addTab(tr("Visual Builder"));
    editorTabs_->addTab(tr("JSON (Read-Only)"));
    layout->addWidget(editorTabs_);

    editorStack_ = new QStackedWidget(pane);

    auto* visualScroll = new QScrollArea(pane);
    visualScroll->setWidgetResizable(true);
    visualScroll->setFrameShape(QFrame::NoFrame);
    auto* visualBody = new QWidget(visualScroll);
    auto* visualLayout = new QVBoxLayout(visualBody);
    visualLayout->setContentsMargins(0, 4, 0, 4);
    visualLayout->setSpacing(10);

    treeEditor_ = new RuleTreeEditor(context_.theme, visualBody);
    connect(treeEditor_, &RuleTreeEditor::changed, this, [this] {
        updateReadOnlyJson();
        schedulePreview();
        orderFocusLater();
    });
    visualLayout->addWidget(treeEditor_);

    actionsEditor_ = new RuleActionsEditor(context_.theme, visualBody);
    connect(actionsEditor_, &RuleActionsEditor::changed, this, [this] {
        updateReadOnlyJson();
        schedulePreview();
        orderFocusLater();
    });
    visualLayout->addWidget(actionsEditor_);
    visualLayout->addStretch(1);

    visualScroll->setWidget(visualBody);
    editorStack_->addWidget(visualScroll);

    jsonView_ = new QPlainTextEdit(pane);
    jsonView_->setObjectName(QStringLiteral("rules.json_view"));
    jsonView_->setAccessibleName(tr("Rule as JSON"));
    jsonView_->setReadOnly(true);
    editorStack_->addWidget(jsonView_);

    connect(editorTabs_, &TabStrip::currentChanged, editorStack_,
            &QStackedWidget::setCurrentIndex);
    layout->addWidget(editorStack_, 2);

    // Save / Revert bar.
    auto* saveBar = new QHBoxLayout;
    revertButton_ = new QPushButton(tr("Revert"), pane);
    revertButton_->setAutoDefault(false);
    connect(revertButton_, &QPushButton::clicked, this, &RulesEditor::revertCurrentRule);
    saveButton_ = new QPushButton(tr("Save Rule"), pane);
    saveButton_->setObjectName(QStringLiteral("rules.save"));
    saveButton_->setDefault(true);
    connect(saveButton_, &QPushButton::clicked, this, &RulesEditor::saveCurrentRule);
    saveBar->addStretch();
    saveBar->addWidget(revertButton_);
    saveBar->addWidget(saveButton_);
    layout->addLayout(saveBar);

    // Live Preview section.
    auto* previewHeader = new QHBoxLayout;
    previewSummaryLabel_ = new QLabel(tr("Preview: edit a rule to test against recent 50 articles"),
                                      pane);
    previewSummaryLabel_->setObjectName(QStringLiteral("rules.preview_summary"));
    previewSummaryLabel_->setWordWrap(true);

    previewAllCheck_ = new QCheckBox(tr("All rules in order"), pane);
    previewAllCheck_->setObjectName(QStringLiteral("rules.preview_all"));
    connect(previewAllCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        previewMode_ = checked ? PreviewMode::AllRulesInOrder : PreviewMode::SelectedRuleOnly;
        requestPreviewNow();
    });

    previewNowButton_ = new QPushButton(tr("Test Rule"), pane);
    previewNowButton_->setObjectName(QStringLiteral("rules.preview_now"));
    previewNowButton_->setAutoDefault(false);
    connect(previewNowButton_, &QPushButton::clicked, this, &RulesEditor::requestPreviewNow);

    previewHeader->addWidget(previewSummaryLabel_, 1);
    previewHeader->addWidget(previewAllCheck_);
    previewHeader->addWidget(previewNowButton_);
    layout->addLayout(previewHeader);

    previewList_ = new QListWidget(pane);
    previewList_->setObjectName(QStringLiteral("rules.preview_list"));
    previewList_->setAccessibleName(tr("Matching articles"));
    previewList_->setMaximumHeight(160);
    layout->addWidget(previewList_, 1);

    return pane;
}

int RulesEditor::selectedRuleIndex() const {
    return currentIndex_;
}

QVector<qint64> RulesEditor::ruleOrderIds() const {
    QVector<qint64> ids;
    ids.reserve(rules_.size());
    for (const RuleDraft& rule : rules_) {
        if (rule.id > 0) ids.append(rule.id);
    }
    return ids;
}

RuleDraft RulesEditor::currentDraft() const {
    RuleDraft draft;
    draft.id = editingRuleId_;
    draft.position = editingPosition_;
    draft.name = nameEdit_->text().trimmed();
    draft.enabled = enabledCheck_->isChecked();
    draft.scope = static_cast<core::RuleScope>(scopeCombo_->currentData().toInt());
    draft.scopeId =
        draft.scope == core::RuleScope::All ? 0 : scopeTargetCombo_->currentData().toLongLong();
    draft.match = treeEditor_->draftNode();
    draft.actions = actionsEditor_->actions();
    draft.stop = actionsEditor_->stopAfterMatch();
    return draft;
}

void RulesEditor::setCurrentDraft(const RuleDraft& draft) {
    loadDraftIntoEditor(draft);
    updateReadOnlyJson();
    schedulePreview();
}

QString RulesEditor::previewSummaryText() const {
    return previewSummaryLabel_->text();
}

QString RulesEditor::readOnlyJsonText() const {
    return jsonView_->toPlainText();
}

void RulesEditor::setPreviewMode(PreviewMode mode) {
    previewMode_ = mode;
    const QSignalBlocker blocker(previewAllCheck_);
    previewAllCheck_->setChecked(mode == PreviewMode::AllRulesInOrder);
    requestPreviewNow();
}

void RulesEditor::setShowHiddenDrawer(bool visible) {
    hiddenDrawer_->setVisible(visible);
    if (hiddenToggleButton_->isChecked() != visible) {
        const QSignalBlocker blocker(hiddenToggleButton_);
        hiddenToggleButton_->setChecked(visible);
    }
    if (visible) hiddenDrawer_->reload();
}

bool RulesEditor::isHiddenDrawerVisible() const {
    return hiddenDrawer_->isVisible();
}

void RulesEditor::reload() {
    if (context_.engine == nullptr) {
        loadDraftIntoEditor(makeBlankDraft());
        return;
    }

    const qint64 keepId = editingRuleId_;
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [](storage::StorageContext& context) {
                     LoadedRulesState out;
                     if (auto err = storage::RuleRepository(context.db).list(&out.rules)) {
                         out.error = err->message;
                         return out;
                     }
                     if (auto err = storage::FolderRepository(context.db).list(&out.folders)) {
                         out.error = err->message;
                         return out;
                     }
                     if (auto err = storage::FeedRepository(context.db).list(&out.feeds)) {
                         out.error = err->message;
                         return out;
                     }
                     return out;
                 })
        .then(this, [this, keepId](QFuture<LoadedRulesState> future) {
            if (future.resultCount() == 0) return;
            const LoadedRulesState state = future.result();
            if (!state.error.isEmpty()) {
                showInlineError(state.error);
                return;
            }
            folders_ = state.folders;
            feeds_ = state.feeds;

            QHash<qint64, Folder> folderById;
            for (const Folder& folder : std::as_const(folders_)) folderById.insert(folder.id, folder);
            folderNames_.clear();
            for (const Folder& folder : std::as_const(folders_)) {
                folderNames_.insert(folder.id, folderBreadcrumb(folderById, folder.id));
            }
            feedTitles_.clear();
            feedUrls_.clear();
            for (const Feed& feed : std::as_const(feeds_)) {
                feedTitles_.insert(feed.id, feed.displayTitle());
                feedUrls_.insert(feed.id, feed.url);
            }

            rules_.clear();
            for (const storage::StoredRule& stored : state.rules) {
                if (auto draft = RuleDraft::fromDefinition(stored.definition, stored.name)) {
                    rules_.append(std::move(*draft));
                }
            }

            rebuildRuleList(keepId);
            emit loaded();
        });
}

void RulesEditor::rebuildRuleList(qint64 keepRuleId) {
    updatingUi_ = true;
    const QSignalBlocker blocker(ruleList_);
    ruleList_->clear();

    int targetRow = -1;
    for (int i = 0; i < static_cast<int>(rules_.size()); ++i) {
        const RuleDraft& rule = rules_.at(i);
        auto* item = new QListWidgetItem(ruleLabel(rule), ruleList_);
        item->setData(Qt::UserRole, rule.id);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable
                       | Qt::ItemIsDragEnabled);
        item->setCheckState(rule.enabled ? Qt::Checked : Qt::Unchecked);
        if (keepRuleId > 0 && rule.id == keepRuleId) targetRow = i;
    }
    updatingUi_ = false;

    if (rules_.isEmpty()) {
        currentIndex_ = -1;
        loadDraftIntoEditor(makeBlankDraft());
        updateReadOnlyJson();
        requestPreviewNow();
    } else {
        if (targetRow < 0) targetRow = 0;
        ruleList_->setCurrentRow(targetRow);
        selectRuleAt(targetRow);
    }

    const bool hasRules = !rules_.isEmpty();
    duplicateButton_->setEnabled(hasRules);
    deleteButton_->setEnabled(hasRules);
    moveUpButton_->setEnabled(hasRules);
    moveDownButton_->setEnabled(hasRules);
}

QString RulesEditor::ruleLabel(const RuleDraft& rule) const {
    QString label = QStringLiteral("%1  [%2]").arg(rule.name,
                                                   scopeChipText(rule.scope, rule.scopeId));
    if (context_.activity != nullptr) {
        label += QLatin1Char('\n')
               + tr("Matched since Tide started: %1").arg(context_.activity->matches(rule.id));
    }
    return label;
}

void RulesEditor::showMatchCounts() {
    // Changing an item's text reports itemChanged, which is how the checkbox is watched.
    const QSignalBlocker blocker(ruleList_);
    for (int row = 0; row < ruleList_->count(); ++row) {
        QListWidgetItem* item = ruleList_->item(row);
        const qint64 id = item->data(Qt::UserRole).toLongLong();
        for (const RuleDraft& rule : std::as_const(rules_)) {
            if (rule.id == id) item->setText(ruleLabel(rule));
        }
    }
    ruleList_->viewport()->update();
}

void RulesEditor::orderFocusLater() {
    // Queued, so that the rows a rebuild replaced are gone first.
    QMetaObject::invokeMethod(this, [this] { orderFocusByLayout(this); }, Qt::QueuedConnection);
}

void RulesEditor::selectRuleAt(int index) {
    if (updatingUi_) return;
    if (index < 0 || index >= static_cast<int>(rules_.size())) {
        currentIndex_ = -1;
        return;
    }
    currentIndex_ = index;
    if (ruleList_->currentRow() != index) {
        const QSignalBlocker blocker(ruleList_);
        ruleList_->setCurrentRow(index);
    }
    clearValidationErrors();
    loadDraftIntoEditor(rules_.at(index));
    updateReadOnlyJson();
    requestPreviewNow();
}

void RulesEditor::createNewRule() {
    currentIndex_ = -1;
    {
        const QSignalBlocker blocker(ruleList_);
        ruleList_->clearSelection();
        ruleList_->setCurrentRow(-1);
    }
    clearValidationErrors();
    loadDraftIntoEditor(makeBlankDraft(static_cast<int>(rules_.size())));
    updateReadOnlyJson();
    nameEdit_->setFocus();
    nameEdit_->selectAll();
    schedulePreview();
}

void RulesEditor::duplicateSelectedRule() {
    if (currentIndex_ < 0 || currentIndex_ >= static_cast<int>(rules_.size())) return;
    if (context_.engine == nullptr) return;

    RuleDraft copy = rules_.at(currentIndex_);
    copy.id = 0;
    copy.name = tr("%1 (Copy)").arg(copy.name);
    const core::RuleDefinition def = copy.toDefinition();
    const QString name = copy.name;

    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [def, name](storage::StorageContext& context) -> QPair<qint64, QString> {
                     storage::StoredRule stored;
                     stored.name = name;
                     stored.definition = def;
                     stored.createdAt = QDateTime::currentSecsSinceEpoch();
                     qint64 newId = 0;
                     if (auto err = storage::RuleRepository(context.db).insert(stored, &newId)) {
                         return {0, err->message};
                     }
                     return {newId, {}};
                 })
        .then(this, [this](QFuture<QPair<qint64, QString>> future) {
            if (future.resultCount() == 0) return;
            const auto [newId, error] = future.result();
            if (!error.isEmpty()) {
                showInlineError(error);
                return;
            }
            editingRuleId_ = newId;
            emit rulesChanged();
            reload();
        });
}

void RulesEditor::deleteSelectedRule() {
    if (currentIndex_ < 0 || currentIndex_ >= static_cast<int>(rules_.size())) return;
    if (context_.engine == nullptr) return;
    const qint64 id = rules_.at(currentIndex_).id;
    if (id <= 0) return;

    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [id](storage::StorageContext& context) -> QString {
                     if (auto err = storage::RuleRepository(context.db).remove(id)) {
                         return err->message;
                     }
                     return {};
                 })
        .then(this, [this](QFuture<QString> future) {
            if (future.resultCount() == 0) return;
            const QString error = future.result();
            if (!error.isEmpty()) {
                showInlineError(error);
                return;
            }
            editingRuleId_ = 0;
            emit rulesChanged();
            reload();
        });
}

void RulesEditor::moveSelectedRuleUp() {
    if (currentIndex_ <= 0 || currentIndex_ >= static_cast<int>(rules_.size())) return;
    QVector<qint64> ids = ruleOrderIds();
    ids.swapItemsAt(currentIndex_, currentIndex_ - 1);
    reorderRules(ids);
}

void RulesEditor::moveSelectedRuleDown() {
    if (currentIndex_ < 0 || currentIndex_ + 1 >= static_cast<int>(rules_.size())) return;
    QVector<qint64> ids = ruleOrderIds();
    ids.swapItemsAt(currentIndex_, currentIndex_ + 1);
    reorderRules(ids);
}

void RulesEditor::reorderRules(const QVector<qint64>& orderedIds) {
    if (context_.engine == nullptr || orderedIds.isEmpty()) return;
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [orderedIds](storage::StorageContext& context) -> QString {
                     if (auto err = storage::RuleRepository(context.db).reorder(orderedIds)) {
                         return err->message;
                     }
                     return {};
                 })
        .then(this, [this](QFuture<QString> future) {
            if (future.resultCount() == 0) return;
            const QString error = future.result();
            if (!error.isEmpty()) {
                showInlineError(error);
                return;
            }
            emit rulesChanged();
            reload();
        });
}

void RulesEditor::saveCurrentRule() {
    clearValidationErrors();
    const RuleDraft draft = currentDraft();
    if (draft.name.isEmpty()) {
        showInlineError(tr("Enter a name for this rule."));
        emit validationFailed(lastValidationError_);
        return;
    }
    if (draft.scope != core::RuleScope::All && draft.scopeId <= 0) {
        showInlineError(tr("Select a folder or feed for this rule's scope."));
        emit validationFailed(lastValidationError_);
        return;
    }

    const core::RuleDefinition def = draft.toDefinition();
    // checkRule, not the compiler alone: a rule with an AI condition is stored but not compiled.
    if (const std::optional<core::RuleError> problem = core::checkRule(def)) {
        const DraftErrorPlace place = locateError(draft, *problem);
        showInlineError(problem->toString(), &place);
        emit validationFailed(lastValidationError_);
        return;
    }

    if (context_.engine == nullptr) return;
    saveButton_->setEnabled(false);
    const QString name = draft.name;

    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [def, name](storage::StorageContext& context) -> QPair<qint64, QString> {
                     storage::RuleRepository repo(context.db);
                     storage::StoredRule stored;
                     stored.name = name;
                     stored.definition = def;
                     stored.createdAt = QDateTime::currentSecsSinceEpoch();
                     if (def.id <= 0) {
                         qint64 newId = 0;
                         if (auto err = repo.insert(stored, &newId)) return {0, err->message};
                         return {newId, {}};
                     }
                     if (auto err = repo.update(stored)) return {def.id, err->message};
                     return {def.id, {}};
                 })
        .then(this, [this](QFuture<QPair<qint64, QString>> future) {
            saveButton_->setEnabled(true);
            if (future.resultCount() == 0) return;
            const auto [savedId, error] = future.result();
            if (!error.isEmpty()) {
                showInlineError(error);
                emit validationFailed(lastValidationError_);
                return;
            }
            editingRuleId_ = savedId;
            emit ruleSaved(savedId);
            emit rulesChanged();
            reload();
        });
}

void RulesEditor::revertCurrentRule() {
    clearValidationErrors();
    if (currentIndex_ >= 0 && currentIndex_ < static_cast<int>(rules_.size())) {
        loadDraftIntoEditor(rules_.at(currentIndex_));
    } else {
        loadDraftIntoEditor(makeBlankDraft());
    }
    updateReadOnlyJson();
    requestPreviewNow();
}

void RulesEditor::requestPreviewNow() {
    previewDebounce_.stop();
    if (!previewer_) return;

    const RuleDraft draft = currentDraft();
    const core::RuleDefinition currentDef = draft.toDefinition();
    if (core::usesAiMatch(currentDef.matchJson)) {
        previewList_->clear();
        previewSummaryLabel_->setText(
            tr("No preview for AI conditions: the AI decides when new posts arrive."));
        return;
    }
    const core::RuleCompileResult compiled = core::RuleCompiler::compile(currentDef);
    if (!compiled.ok()) {
        previewList_->clear();
        previewSummaryLabel_->setText(
            tr("Preview unavailable: %1").arg(compiled.error.message));
        return;
    }

    QVector<core::RuleDefinition> defs;
    if (previewMode_ == PreviewMode::SelectedRuleOnly) {
        defs.append(currentDef);
    } else {
        // First rule supplies the sample scope; RuleEngine evaluates in (position, id) order.
        defs.append(currentDef);
        for (const RuleDraft& other : std::as_const(rules_)) {
            if (!other.enabled) continue;
            if (draft.id > 0 && other.id == draft.id) continue;
            defs.append(other.toDefinition());
        }
    }
    previewer_->request(defs);
}

QByteArray RulesEditor::exportRulesJson() const {
    return exportRules(rules_, scopeNames());
}

RuleImport RulesEditor::importRulesJson(const QByteArray& json) {
    const RuleImport imported = importRules(json, scopeNames());
    if (!imported.error.isEmpty()) {
        showInlineError(imported.error);
        return imported;
    }
    if (!imported.problems.isEmpty()) {
        showInlineError(imported.problems.join(QLatin1Char('\n')));
    } else {
        clearValidationErrors();
    }

    if (context_.engine == nullptr || imported.rules.isEmpty()) return imported;

    const QVector<RuleDraft> toInsert = imported.rules;
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [toInsert](storage::StorageContext& context) -> QString {
                     storage::Transaction tx(context.db, "import rules");
                     if (auto err = tx.failure()) return err->message;
                     storage::RuleRepository repo(context.db);
                     const qint64 now = QDateTime::currentSecsSinceEpoch();
                     for (const RuleDraft& draft : toInsert) {
                         storage::StoredRule stored;
                         stored.name = draft.name;
                         stored.definition = draft.toDefinition();
                         stored.definition.id = 0;
                         stored.createdAt = now;
                         qint64 newId = 0;
                         if (auto err = repo.insert(stored, &newId)) return err->message;
                     }
                     if (auto err = tx.commit()) return err->message;
                     return {};
                 })
        .then(this, [this](QFuture<QString> future) {
            if (future.resultCount() == 0) return;
            const QString error = future.result();
            if (!error.isEmpty()) {
                showInlineError(error);
                return;
            }
            emit rulesChanged();
            reload();
        });
    return imported;
}

void RulesEditor::exportToFileDialog() {
    QPointer<RulesEditor> guard(this);
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Export Rules"), QStringLiteral("tide-rules.json"),
        tr("JSON files (*.json);;All files (*)"));
    if (!guard || path.isEmpty()) return;
    if (!exportToFile(path)) {
        showInlineError(tr("Could not write rules file."));
    }
}

void RulesEditor::importFromFileDialog() {
    QPointer<RulesEditor> guard(this);
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Import Rules"), QString(), tr("JSON files (*.json);;All files (*)"));
    if (!guard || path.isEmpty()) return;
    importFromFile(path);
}

bool RulesEditor::exportToFile(const QString& path) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    const QByteArray payload = exportRulesJson();
    if (file.write(payload) != payload.size()) return false;
    return file.commit();
}

void RulesEditor::importFromFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        showInlineError(tr("Could not open %1.").arg(path));
        return;
    }
    importRulesJson(file.readAll());
}

void RulesEditor::loadDraftIntoEditor(const RuleDraft& draft) {
    updatingUi_ = true;
    editingRuleId_ = draft.id;
    editingPosition_ = draft.position;

    nameEdit_->setText(draft.name);
    enabledCheck_->setChecked(draft.enabled);

    {
        const QSignalBlocker scopeBlocker(scopeCombo_);
        const int idx = scopeCombo_->findData(static_cast<int>(draft.scope));
        if (idx >= 0) scopeCombo_->setCurrentIndex(idx);
    }
    populateScopeTargets();
    if (draft.scope != core::RuleScope::All) {
        const QSignalBlocker targetBlocker(scopeTargetCombo_);
        const int idx = scopeTargetCombo_->findData(draft.scopeId);
        if (idx >= 0) scopeTargetCombo_->setCurrentIndex(idx);
    }

    treeEditor_->setDraftNode(draft.match);
    actionsEditor_->setActions(draft.actions, draft.stop);
    updatingUi_ = false;
    orderFocusLater();
}

void RulesEditor::populateScopeTargets() {
    const QSignalBlocker blocker(scopeTargetCombo_);
    const auto scope = static_cast<core::RuleScope>(scopeCombo_->currentData().toInt());
    scopeTargetCombo_->clear();
    if (scope == core::RuleScope::Folder) {
        for (const Folder& folder : std::as_const(folders_)) {
            scopeTargetCombo_->addItem(folderNames_.value(folder.id, folder.name), folder.id);
        }
        scopeTargetCombo_->setVisible(true);
    } else if (scope == core::RuleScope::Feed) {
        for (const Feed& feed : std::as_const(feeds_)) {
            scopeTargetCombo_->addItem(feedTitles_.value(feed.id, feed.displayTitle()), feed.id);
        }
        scopeTargetCombo_->setVisible(true);
    } else {
        scopeTargetCombo_->setVisible(false);
    }
}

void RulesEditor::updateReadOnlyJson() {
    const RuleDraft draft = currentDraft();
    const core::RuleDefinition def = draft.toDefinition();
    const QJsonObject combined{
        {QStringLiteral("name"), draft.name},
        {QStringLiteral("enabled"), draft.enabled},
        {QStringLiteral("stop"), draft.stop},
        {QStringLiteral("match"), QJsonDocument::fromJson(def.matchJson.toUtf8()).object()},
        {QStringLiteral("action"), QJsonDocument::fromJson(def.actionJson.toUtf8()).object()},
    };
    jsonView_->setPlainText(
        QString::fromUtf8(QJsonDocument(combined).toJson(QJsonDocument::Indented)));
}

void RulesEditor::schedulePreview() {
    if (updatingUi_) return;
    previewDebounce_.start();
}

void RulesEditor::onPreviewReady(const services::RulePreview& preview) {
    lastPreview_ = preview;
    previewList_->clear();
    if (!preview.error.isEmpty()) {
        previewSummaryLabel_->setText(tr("Preview error: %1").arg(preview.error));
        emit previewUpdated(preview);
        return;
    }

    const int total = static_cast<int>(preview.articles.size());
    previewSummaryLabel_->setText(
        tr("Matched %1 of %2 recent article(s)").arg(preview.matched).arg(total));

    int shown = 0;
    for (const services::RulePreviewArticle& article : preview.articles) {
        if (!article.matched()) continue;
        if (shown >= kMaxPreviewTitles) break;
        const QString title = article.title.isEmpty() ? tr("(Untitled)") : article.title;
        const QString actions = formatOutcomeActions(article.outcome);
        previewList_->addItem(QStringLiteral("%1  —  [%2]").arg(title, actions));
        ++shown;
    }
    emit previewUpdated(preview);
}

void RulesEditor::onListReordered() {
    if (updatingUi_) return;
    QVector<qint64> ids;
    ids.reserve(ruleList_->count());
    for (int row = 0; row < ruleList_->count(); ++row) {
        if (const QListWidgetItem* item = ruleList_->item(row)) {
            const qint64 id = item->data(Qt::UserRole).toLongLong();
            if (id > 0) ids.append(id);
        }
    }
    reorderRules(ids);
}

void RulesEditor::onRuleCheckChanged(QListWidgetItem* item) {
    if (updatingUi_ || item == nullptr || context_.engine == nullptr) return;
    const qint64 id = item->data(Qt::UserRole).toLongLong();
    if (id <= 0) return;
    const bool enabled = item->checkState() == Qt::Checked;

    for (RuleDraft& rule : rules_) {
        if (rule.id == id) {
            if (rule.enabled == enabled) return;
            rule.enabled = enabled;
            break;
        }
    }
    if (editingRuleId_ == id) {
        const QSignalBlocker blocker(enabledCheck_);
        enabledCheck_->setChecked(enabled);
        updateReadOnlyJson();
    }
    schedulePreview();

    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [id, enabled](storage::StorageContext& context) -> QString {
                     if (auto err = storage::RuleRepository(context.db).setEnabled(id, enabled)) {
                         return err->message;
                     }
                     return {};
                 })
        .then(this, [this](QFuture<QString> future) {
            if (future.resultCount() == 0) return;
            const QString error = future.result();
            if (!error.isEmpty()) showInlineError(error);
            else emit rulesChanged();
        });
}

void RulesEditor::clearValidationErrors() {
    lastValidationError_.clear();
    errorBanner_->hide();
    errorBanner_->clear();
    treeEditor_->clearErrors();
    actionsEditor_->clearErrors();
}

void RulesEditor::showInlineError(const QString& message, const DraftErrorPlace* place) {
    lastValidationError_ = message;
    errorBanner_->setText(message);
    errorBanner_->setVisible(!message.isEmpty());
    if (place == nullptr) return;
    if (place->area == DraftErrorPlace::Area::Condition) {
        treeEditor_->setErrorAt(place->nodePath, message);
    } else if (place->area == DraftErrorPlace::Area::Action) {
        actionsEditor_->setErrorAt(place->actionIndex, message);
    }
}

QString RulesEditor::scopeChipText(core::RuleScope scope, qint64 scopeId) const {
    switch (scope) {
    case core::RuleScope::Folder:
        return tr("Folder: %1").arg(folderNames_.value(scopeId, tr("#%1").arg(scopeId)));
    case core::RuleScope::Feed:
        return tr("Feed: %1").arg(feedTitles_.value(scopeId, tr("#%1").arg(scopeId)));
    case core::RuleScope::All:
        break;
    }
    return tr("All");
}

RuleScopeNames RulesEditor::scopeNames() const {
    RuleScopeNames names;
    names.folders = folderNames_;
    names.feedUrls = feedUrls_;
    return names;
}

void RulesEditor::applyTheme() {
    const Theme& theme = themeOf(context_.theme);
    errorBanner_->setStyleSheet(
        QStringLiteral("QLabel { color: %1; padding: 6px 8px; border: 1px solid %1; "
                       "border-radius: 4px; }")
            .arg(theme.danger.name()));
    previewSummaryLabel_->setStyleSheet(
        QStringLiteral("QLabel { color: %1; }").arg(theme.muted.name()));
}

}  // namespace tide::ui
