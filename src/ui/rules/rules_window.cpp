#include "ui/rules/rules_window.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

#include "services/rule_preview.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/rule_queries.h"
#include "storage/storage_engine.h"
#include "ui/rules/rule_draft.h"

namespace tide::ui {

RulesWindow::RulesWindow(const AppContext& context, QWidget* parent)
    : QDialog(parent), context_(context) {
    setWindowTitle(tr("Rules"));
    resize(780, 520);
    setObjectName(QStringLiteral("rules.window"));

    if (context_.engine != nullptr) {
        previewer_ = new services::RulePreviewer(*context_.engine, this);
        connect(previewer_, &services::RulePreviewer::ready, this, &RulesWindow::onPreviewReady);
    }

    auto* root = new QHBoxLayout(this);
    auto* leftCol = new QVBoxLayout;
    list_ = new QListWidget(this);
    list_->setAccessibleName(tr("Rules list"));
    leftCol->addWidget(list_);

    auto* leftBtns = new QHBoxLayout;
    auto* newBtn = new QPushButton(tr("New Rule"), this);
    deleteBtn_ = new QPushButton(tr("Delete"), this);
    unhideBtn_ = new QPushButton(tr("Unhide Hidden Posts"), this);
    leftBtns->addWidget(newBtn);
    leftBtns->addWidget(deleteBtn_);
    leftCol->addLayout(leftBtns);
    leftCol->addWidget(unhideBtn_);
    root->addLayout(leftCol, 1);

    auto* rightCol = new QVBoxLayout;
    auto* form = new QFormLayout;
    nameEdit_ = new QLineEdit(this);
    nameEdit_->setPlaceholderText(tr("Rule name"));
    nameEdit_->setAccessibleName(tr("Rule name"));
    enabledCheck_ = new QCheckBox(tr("Enabled"), this);
    enabledCheck_->setChecked(true);
    stopCheck_ = new QCheckBox(tr("Stop processing later rules"), this);

    fieldBox_ = new QComboBox(this);
    fieldBox_->addItems({QStringLiteral("title"), QStringLiteral("content"),
                         QStringLiteral("author"), QStringLiteral("url"),
                         QStringLiteral("feed_url_host")});
    fieldBox_->setAccessibleName(tr("Match field"));

    opBox_ = new QComboBox(this);
    opBox_->addItems({QStringLiteral("contains"), QStringLiteral("not_contains"),
                      QStringLiteral("equals"), QStringLiteral("starts_with"),
                      QStringLiteral("ends_with"), QStringLiteral("matches_regex")});
    opBox_->setAccessibleName(tr("Match operator"));

    valueEdit_ = new QLineEdit(this);
    valueEdit_->setPlaceholderText(tr("Text or pattern to match"));
    valueEdit_->setAccessibleName(tr("Match value"));

    actionBox_ = new QComboBox(this);
    actionBox_->addItems({QStringLiteral("mark_read"), QStringLiteral("star"),
                          QStringLiteral("hide"), QStringLiteral("add_tag"),
                          QStringLiteral("notify"), QStringLiteral("send_webhook")});
    actionBox_->setAccessibleName(tr("Action"));

    actionArgEdit_ = new QLineEdit(this);
    actionArgEdit_->setPlaceholderText(tr("Tag name or target id (when required)"));
    actionArgEdit_->setAccessibleName(tr("Action argument"));

    form->addRow(tr("Name"), nameEdit_);
    form->addRow({}, enabledCheck_);
    form->addRow({}, stopCheck_);
    form->addRow(tr("Field"), fieldBox_);
    form->addRow(tr("Operator"), opBox_);
    form->addRow(tr("Value"), valueEdit_);
    form->addRow(tr("Action"), actionBox_);
    form->addRow(tr("Argument"), actionArgEdit_);
    rightCol->addLayout(form);

    auto* editBtns = new QHBoxLayout;
    saveBtn_ = new QPushButton(tr("Save Rule"), this);
    auto* previewBtn = new QPushButton(tr("Preview on Recent Posts"), this);
    editBtns->addWidget(saveBtn_);
    editBtns->addWidget(previewBtn);
    rightCol->addLayout(editBtns);

    statusLabel_ = new QLabel(this);
    statusLabel_->setWordWrap(true);
    rightCol->addWidget(statusLabel_);

    previewList_ = new QListWidget(this);
    previewList_->setAccessibleName(tr("Rule preview matches"));
    rightCol->addWidget(previewList_, 1);
    root->addLayout(rightCol, 2);

    connect(list_, &QListWidget::currentRowChanged, this, &RulesWindow::onRuleSelected);
    connect(newBtn, &QPushButton::clicked, this, &RulesWindow::onNewRule);
    connect(saveBtn_, &QPushButton::clicked, this, &RulesWindow::onSaveRule);
    connect(deleteBtn_, &QPushButton::clicked, this, &RulesWindow::onDeleteRule);
    connect(previewBtn, &QPushButton::clicked, this, &RulesWindow::onPreview);
    connect(unhideBtn_, &QPushButton::clicked, this, &RulesWindow::onUnhideAll);

    reload();
}

RulesWindow::~RulesWindow() = default;

void RulesWindow::reload() {
    if (context_.engine == nullptr) return;
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [](storage::StorageContext& ctx) {
                     QVector<storage::StoredRule> out;
                     storage::RuleRepository(ctx.db).list(&out);
                     return out;
                 })
        .then(this, [this](const QVector<storage::StoredRule>& rows) {
            rules_ = rows;
            list_->clear();
            for (const storage::StoredRule& r : rules_) {
                list_->addItem(r.definition.enabled ? r.name
                                                    : tr("%1 (disabled)").arg(r.name));
            }
            if (!rules_.isEmpty()) list_->setCurrentRow(0);
        });
}

void RulesWindow::onRuleSelected(int row) {
    if (row < 0 || row >= rules_.size()) {
        editingId_ = 0;
        return;
    }
    const storage::StoredRule& r = rules_[row];
    editingId_ = r.definition.id;
    nameEdit_->setText(r.name);
    enabledCheck_->setChecked(r.definition.enabled);
    stopCheck_->setChecked(r.definition.stop);
    if (const auto draft = RuleDraft::fromDefinition(r.definition, r.name)) {
        if (!draft->match.children.isEmpty()) {
            const DraftNode& cond = draft->match.children.first();
            fieldBox_->setCurrentText(cond.field);
            opBox_->setCurrentText(cond.op);
            valueEdit_->setText(cond.value);
        }
        if (!draft->actions.isEmpty()) {
            actionBox_->setCurrentText(draft->actions.first().type);
            actionArgEdit_->setText(draft->actions.first().arg);
        }
    }
}

void RulesWindow::onNewRule() {
    editingId_ = 0;
    list_->clearSelection();
    nameEdit_->clear();
    enabledCheck_->setChecked(true);
    stopCheck_->setChecked(false);
    valueEdit_->clear();
    actionArgEdit_->clear();
    statusLabel_->clear();
    nameEdit_->setFocus();
}

void RulesWindow::onSaveRule() {
    if (context_.engine == nullptr) return;
    RuleDraft draft;
    draft.id = editingId_;
    draft.name = nameEdit_->text().trimmed();
    draft.enabled = enabledCheck_->isChecked();
    draft.stop = stopCheck_->isChecked();
    draft.match = DraftNode::group(
        DraftNode::Kind::All,
        {DraftNode::condition(fieldBox_->currentText(), opBox_->currentText(), valueEdit_->text())});
    draft.actions = {{actionBox_->currentText(), actionArgEdit_->text().trimmed()}};

    storage::StoredRule stored;
    stored.name = draft.name;
    stored.definition = draft.toDefinition();
    stored.createdAt = QDateTime::currentSecsSinceEpoch();

    const bool isUpdate = editingId_ > 0;
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [stored, isUpdate](storage::StorageContext& ctx) -> QString {
                     storage::RuleRepository repo(ctx.db);
                     if (isUpdate) {
                         if (auto err = repo.update(stored)) return err->message;
                         return {};
                     }
                     qint64 newId = 0;
                     if (auto err = repo.insert(stored, &newId)) return err->message;
                     return {};
                 })
        .then(this, [this](const QString& err) {
            if (!err.isEmpty()) {
                statusLabel_->setText(err);
                return;
            }
            statusLabel_->setText(tr("Rule saved."));
            reload();
        });
}

void RulesWindow::onDeleteRule() {
    if (context_.engine == nullptr || editingId_ <= 0) return;
    const qint64 id = editingId_;
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [id](storage::StorageContext& ctx) {
                     return !storage::RuleRepository(ctx.db).remove(id).has_value();
                 })
        .then(this, [this](bool ok) {
            statusLabel_->setText(ok ? tr("Rule deleted.") : tr("Could not delete rule."));
            editingId_ = 0;
            reload();
        });
}

void RulesWindow::onPreview() {
    if (previewer_ == nullptr) return;
    RuleDraft draft;
    draft.id = editingId_ > 0 ? editingId_ : 1;
    draft.name = nameEdit_->text().trimmed().isEmpty() ? tr("Preview") : nameEdit_->text().trimmed();
    draft.enabled = true;
    draft.match = DraftNode::group(
        DraftNode::Kind::All,
        {DraftNode::condition(fieldBox_->currentText(), opBox_->currentText(), valueEdit_->text())});
    draft.actions = {{actionBox_->currentText(), actionArgEdit_->text().trimmed()}};
    statusLabel_->setText(tr("Checking recent posts..."));
    previewer_->request({draft.toDefinition()});
}

void RulesWindow::onPreviewReady(const services::RulePreview& preview) {
    previewList_->clear();
    if (!preview.error.isEmpty()) {
        statusLabel_->setText(preview.error);
        return;
    }
    statusLabel_->setText(
        tr("Matched %1 of %2 recent posts.").arg(preview.matched).arg(preview.articles.size()));
    for (const services::RulePreviewArticle& a : preview.articles) {
        if (a.matched()) {
            previewList_->addItem(QStringLiteral("[%1] %2").arg(a.feedTitle, a.title));
        }
    }
}

void RulesWindow::onUnhideAll() {
    if (context_.engine == nullptr) return;
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [](storage::StorageContext& ctx) -> int {
                     QVector<ArticleListItem> items;
                     storage::ArticleRepository repo(ctx.db);
                     if (auto err = storage::hiddenArticles(ctx.db, 1000, &items)) return -1;
                     int count = 0;
                     for (const ArticleListItem& item : items) {
                         if (!repo.setHidden(item.id, false)) ++count;
                     }
                     return count;
                 })
        .then(this, [this](int count) {
            if (count < 0) {
                statusLabel_->setText(tr("Could not unhide posts."));
            } else {
                statusLabel_->setText(tr("Unhid %1 post(s).").arg(count));
            }
        });
}

}  // namespace tide::ui
