#include "ui/rules/rule_actions_editor.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayoutItem>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <utility>

#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {

struct ActionChoice {
    const char* type;
    const char* label;
};

constexpr ActionChoice kActionChoices[] = {
    {"mark_read", "Mark as read"},
    {"star", "Star article"},
    {"tag", "Add tag"},
    {"notify", "Send notification"},
    {"hide", "Hide article"},
    {"webhook", "Send to webhook"},
};

QString argPlaceholder(const QString& type) {
    if (type == QLatin1String("tag")) return RuleActionsEditor::tr("Tag name");
    if (type == QLatin1String("webhook")) return RuleActionsEditor::tr("Webhook target key");
    return RuleActionsEditor::tr("Argument");
}

void clearLayout(QLayout* layout) {
    while (layout->count() > 0) {
        QLayoutItem* item = layout->takeAt(0);
        if (QWidget* widget = item->widget()) widget->deleteLater();
        if (QLayout* child = item->layout()) clearLayout(child);
        delete item;
    }
}

}  // namespace

RuleActionsEditor::RuleActionsEditor(const ThemeManager* theme, QWidget* parent)
    : QWidget(parent), theme_(theme) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(6);

    auto* header = new QHBoxLayout;
    header->addWidget(new QLabel(tr("Then perform these actions:"), this));
    header->addStretch();
    auto* addButton = new QPushButton(tr("+ Action"), this);
    addButton->setAutoDefault(false);
    connect(addButton, &QPushButton::clicked, this, [this] {
        actions_.append(DraftAction{QStringLiteral("mark_read"), {}});
        rebuild();
        emit changed();
    });
    header->addWidget(addButton);
    root->addLayout(header);

    generalError_ = new QLabel(this);
    generalError_->setWordWrap(true);
    generalError_->hide();
    root->addWidget(generalError_);

    rowsLayout_ = new QVBoxLayout;
    rowsLayout_->setSpacing(4);
    root->addLayout(rowsLayout_);

    stopCheck_ = new QCheckBox(tr("Stop evaluating later rules when this rule matches"), this);
    connect(stopCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        stop_ = checked;
        emit changed();
    });
    root->addWidget(stopCheck_);

    if (theme_ != nullptr) {
        connect(theme_, &ThemeManager::changed, this, &RuleActionsEditor::applyTheme);
    }
    applyTheme();
    rebuild();
}

void RuleActionsEditor::setActions(const QVector<DraftAction>& actions, bool stop) {
    actions_ = actions;
    stop_ = stop;
    const QSignalBlocker blocker(stopCheck_);
    stopCheck_->setChecked(stop_);
    clearErrors();
    rebuild();
}

void RuleActionsEditor::setErrorAt(int actionIndex, const QString& message) {
    hasError_ = !message.isEmpty();
    errorIndex_ = actionIndex;
    errorMessage_ = message;
    updateErrorLabels();
}

void RuleActionsEditor::clearErrors() {
    hasError_ = false;
    errorIndex_ = -1;
    errorMessage_.clear();
    updateErrorLabels();
}

void RuleActionsEditor::rebuild() {
    rowErrors_.clear();
    clearLayout(rowsLayout_);
    const Theme& theme = themeOf(theme_);

    const int count = static_cast<int>(actions_.size());
    for (int i = 0; i < count; ++i) {
        auto* rowBox = new QWidget(this);
        auto* vbox = new QVBoxLayout(rowBox);
        vbox->setContentsMargins(0, 0, 0, 0);
        vbox->setSpacing(2);

        auto* hbox = new QHBoxLayout;
        hbox->setSpacing(6);

        auto* typeCombo = new QComboBox(rowBox);
        typeCombo->setAccessibleName(tr("Action"));
        bool known = false;
        for (const ActionChoice& choice : kActionChoices) {
            const QString key = QString::fromLatin1(choice.type);
            typeCombo->addItem(tr(choice.label), key);
            if (key == actions_.at(i).type) known = true;
        }
        if (!known && !actions_.at(i).type.isEmpty()) {
            typeCombo->addItem(actions_.at(i).type, actions_.at(i).type);
        }
        const int idx = typeCombo->findData(actions_.at(i).type);
        if (idx >= 0) typeCombo->setCurrentIndex(idx);

        auto* argEdit = new QLineEdit(actions_.at(i).arg, rowBox);
        argEdit->setAccessibleName(tr("Action argument"));
        argEdit->setPlaceholderText(argPlaceholder(actions_.at(i).type));
        argEdit->setVisible(actionTakesArgument(actions_.at(i).type));

        connect(typeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this, i, typeCombo, argEdit](int) {
                    if (i < 0 || i >= static_cast<int>(actions_.size())) return;
                    const QString nextType = typeCombo->currentData().toString();
                    actions_[i].type = nextType;
                    const bool needsArg = actionTakesArgument(nextType);
                    argEdit->setVisible(needsArg);
                    argEdit->setPlaceholderText(argPlaceholder(nextType));
                    if (!needsArg) actions_[i].arg.clear();
                    emit changed();
                });

        connect(argEdit, &QLineEdit::textChanged, this, [this, i](const QString& text) {
            if (i < 0 || i >= static_cast<int>(actions_.size())) return;
            actions_[i].arg = text;
            emit changed();
        });

        auto* removeBtn = new QPushButton(tr("×"), rowBox);
        removeBtn->setAccessibleName(tr("Remove action"));
        removeBtn->setAutoDefault(false);
        removeBtn->setFixedWidth(28);
        removeBtn->setProperty("compact", true);
        removeBtn->setToolTip(tr("Remove action"));
        connect(removeBtn, &QPushButton::clicked, this, [this, i] {
            if (i < 0 || i >= static_cast<int>(actions_.size())) return;
            actions_.removeAt(i);
            rebuild();
            emit changed();
        });

        hbox->addWidget(typeCombo);
        hbox->addWidget(argEdit, 1);
        hbox->addWidget(removeBtn);
        vbox->addLayout(hbox);

        auto* errLabel = new QLabel(rowBox);
        errLabel->setWordWrap(true);
        errLabel->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(theme.danger.name()));
        errLabel->hide();
        rowErrors_.append(errLabel);
        vbox->addWidget(errLabel);

        rowsLayout_->addWidget(rowBox);
    }

    updateErrorLabels();
}

void RuleActionsEditor::updateErrorLabels() {
    const bool showGeneral = hasError_ && (errorIndex_ < 0 || errorIndex_ >= static_cast<int>(rowErrors_.size()));
    generalError_->setText(showGeneral ? errorMessage_ : QString());
    generalError_->setVisible(showGeneral);

    for (int i = 0; i < static_cast<int>(rowErrors_.size()); ++i) {
        const bool match = hasError_ && i == errorIndex_;
        rowErrors_[i]->setText(match ? errorMessage_ : QString());
        rowErrors_[i]->setVisible(match);
    }
}

void RuleActionsEditor::applyTheme() {
    const Theme& theme = themeOf(theme_);
    generalError_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(theme.danger.name()));
    for (QLabel* label : std::as_const(rowErrors_)) {
        label->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(theme.danger.name()));
    }
}

}  // namespace tide::ui
