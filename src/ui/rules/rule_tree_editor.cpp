#include "ui/rules/rule_tree_editor.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayoutItem>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {

struct ChoiceItem {
    const char* key;
    const char* label;
};

constexpr ChoiceItem kFields[] = {
    {"title", "Title"},
    {"content", "Content"},
    {"author", "Author"},
    {"url", "URL"},
    {"domain", "Domain"},
    {"word_count", "Word count"},
    {"has_enclosure", "Has attachment"},
    {"ai_matches", "Description (AI)"},
};

QVector<QPair<QString, QString>> operatorsForField(const QString& field) {
    if (field == kAiField) {
        return {{kAiField, RuleTreeEditor::tr("matches")}};
    }
    if (field == QLatin1String("has_enclosure")) {
        return {{QStringLiteral("equals"), RuleTreeEditor::tr("is")}};
    }
    if (field == QLatin1String("word_count")) {
        return {
            {QStringLiteral("gt"), RuleTreeEditor::tr("greater than")},
            {QStringLiteral("lt"), RuleTreeEditor::tr("less than")},
            {QStringLiteral("equals"), RuleTreeEditor::tr("equals")},
        };
    }
    QVector<QPair<QString, QString>> ops{
        {QStringLiteral("contains"), RuleTreeEditor::tr("contains")},
        {QStringLiteral("not_contains"), RuleTreeEditor::tr("does not contain")},
        {QStringLiteral("equals"), RuleTreeEditor::tr("equals")},
        {QStringLiteral("starts_with"), RuleTreeEditor::tr("starts with")},
        {QStringLiteral("ends_with"), RuleTreeEditor::tr("ends with")},
        {QStringLiteral("matches"), RuleTreeEditor::tr("matches regex")},
    };
    if (field == QLatin1String("url") || field == QLatin1String("domain")) {
        ops.append({QStringLiteral("in_domain"), RuleTreeEditor::tr("in domain")});
    }
    return ops;
}

bool isNumericField(const QString& field) {
    return field == QLatin1String("word_count");
}

bool isBoolField(const QString& field) {
    return field == QLatin1String("has_enclosure");
}

QString defaultOpForField(const QString& field) {
    if (field == kAiField) return kAiField;
    if (isBoolField(field)) return QStringLiteral("equals");
    if (isNumericField(field)) return QStringLiteral("gt");
    return QStringLiteral("contains");
}

QString defaultValueForField(const QString& field) {
    if (isBoolField(field)) return QStringLiteral("true");
    if (isNumericField(field)) return QStringLiteral("100");
    return {};
}

bool isTextOpValidForField(const QString& field, const QString& op) {
    const auto ops = operatorsForField(field);
    for (const auto& pair : ops) {
        if (pair.first == op) return true;
    }
    return false;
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

RuleTreeEditor::RuleTreeEditor(const ThemeManager* theme, QWidget* parent)
    : QWidget(parent), theme_(theme), rootLayout_(new QVBoxLayout(this)) {
    rootLayout_->setContentsMargins(0, 0, 0, 0);
    rootLayout_->setSpacing(6);
    if (theme_ != nullptr) {
        connect(theme_, &ThemeManager::changed, this, &RuleTreeEditor::applyTheme);
    }
    rebuild();
}

void RuleTreeEditor::setDraftNode(const DraftNode& root) {
    root_ = root.kind == DraftNode::Kind::Condition
                ? DraftNode::group(DraftNode::Kind::All, {root})
                : root;
    clearErrors();
    rebuild();
}

void RuleTreeEditor::setErrorAt(const QVector<int>& nodePath, const QString& message) {
    hasError_ = !message.isEmpty();
    errorPath_ = nodePath;
    errorMessage_ = message;
    updateErrorLabels();
}

void RuleTreeEditor::clearErrors() {
    hasError_ = false;
    errorPath_.clear();
    errorMessage_.clear();
    updateErrorLabels();
}

DraftNode* RuleTreeEditor::nodeAt(const QVector<int>& path) {
    DraftNode* current = &root_;
    for (const int index : path) {
        if (index < 0 || index >= static_cast<int>(current->children.size())) return nullptr;
        current = &current->children[index];
    }
    return current;
}

void RuleTreeEditor::rebuild() {
    errorLabels_.clear();
    clearLayout(rootLayout_);
    rootLayout_->addWidget(buildGroupWidget({}, 0));
    updateErrorLabels();
}

QWidget* RuleTreeEditor::buildGroupWidget(const QVector<int>& path, int depth) {
    const DraftNode* node = nodeAt(path);
    if (node == nullptr) return new QWidget(this);

    const Theme& theme = themeOf(theme_);
    auto* frame = new QFrame(this);
    frame->setFrameShape(QFrame::StyledPanel);
    frame->setStyleSheet(
        QStringLiteral("QFrame { border: 1px solid %1; border-radius: 6px; background: %2; }")
            .arg(theme.border.name(), depth % 2 == 0 ? theme.surface.name() : theme.rail.name()));

    auto* layout = new QVBoxLayout(frame);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(6);

    auto* header = new QHBoxLayout;
    auto* kindCombo = new QComboBox(frame);
    kindCombo->setAccessibleName(tr("How conditions combine"));
    kindCombo->addItem(tr("Match ALL of the following"), static_cast<int>(DraftNode::Kind::All));
    kindCombo->addItem(tr("Match ANY of the following"), static_cast<int>(DraftNode::Kind::Any));
    kindCombo->addItem(tr("Match NONE of the following (NOT)"),
                       static_cast<int>(DraftNode::Kind::None));
    const int kindIndex = kindCombo->findData(static_cast<int>(node->kind));
    if (kindIndex >= 0) kindCombo->setCurrentIndex(kindIndex);
    connect(kindCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, path, kindCombo](int) {
                if (DraftNode* target = nodeAt(path)) {
                    target->kind = static_cast<DraftNode::Kind>(kindCombo->currentData().toInt());
                    emit changed();
                }
            });
    header->addWidget(kindCombo);

    auto* addCondBtn = new QPushButton(tr("+ Condition"), frame);
    addCondBtn->setAutoDefault(false);
    connect(addCondBtn, &QPushButton::clicked, this, [this, path] {
        if (DraftNode* target = nodeAt(path)) {
            target->children.append(
                DraftNode::condition(QStringLiteral("title"), QStringLiteral("contains"), {}));
            rebuild();
            emit changed();
        }
    });
    header->addWidget(addCondBtn);

    auto* addGroupBtn = new QPushButton(tr("+ Group"), frame);
    addGroupBtn->setAutoDefault(false);
    addGroupBtn->setEnabled(depth + 1 < core::kMaxRuleDepth);
    connect(addGroupBtn, &QPushButton::clicked, this, [this, path] {
        if (DraftNode* target = nodeAt(path)) {
            target->children.append(DraftNode::group(
                DraftNode::Kind::Any,
                {DraftNode::condition(QStringLiteral("title"), QStringLiteral("contains"), {})}));
            rebuild();
            emit changed();
        }
    });
    header->addWidget(addGroupBtn);
    header->addStretch();

    if (!path.isEmpty()) {
        auto* removeBtn = new QPushButton(tr("Remove"), frame);
        removeBtn->setAutoDefault(false);
        connect(removeBtn, &QPushButton::clicked, this, [this, path] {
            QVector<int> parentPath = path;
            const int childIndex = parentPath.takeLast();
            if (DraftNode* parentNode = nodeAt(parentPath)) {
                if (childIndex >= 0 && childIndex < static_cast<int>(parentNode->children.size())) {
                    parentNode->children.removeAt(childIndex);
                    rebuild();
                    emit changed();
                }
            }
        });
        header->addWidget(removeBtn);
    }
    layout->addLayout(header);

    auto* errLabel = new QLabel(frame);
    errLabel->setWordWrap(true);
    errLabel->setStyleSheet(QStringLiteral("QLabel { color: %1; border: none; background: none; }")
                                .arg(theme.danger.name()));
    errLabel->hide();
    errorLabels_.append({path, errLabel});
    layout->addWidget(errLabel);

    const int childCount = static_cast<int>(node->children.size());
    for (int i = 0; i < childCount; ++i) {
        QVector<int> childPath = path;
        childPath.append(i);
        const DraftNode& child = node->children.at(i);
        if (child.kind == DraftNode::Kind::Condition) {
            layout->addWidget(buildConditionWidget(childPath));
        } else {
            layout->addWidget(buildGroupWidget(childPath, depth + 1));
        }
    }

    return frame;
}

QWidget* RuleTreeEditor::buildConditionWidget(const QVector<int>& path) {
    const DraftNode* node = nodeAt(path);
    if (node == nullptr) return new QWidget(this);

    const Theme& theme = themeOf(theme_);
    auto* container = new QWidget(this);
    auto* vbox = new QVBoxLayout(container);
    vbox->setContentsMargins(4, 2, 4, 2);
    vbox->setSpacing(3);

    auto* row = new QHBoxLayout;
    row->setSpacing(6);

    auto* fieldCombo = new QComboBox(container);
    fieldCombo->setAccessibleName(tr("Condition field"));
    bool fieldKnown = false;
    for (const ChoiceItem& item : kFields) {
        const QString key = QString::fromLatin1(item.key);
        fieldCombo->addItem(tr(item.label), key);
        if (key == node->field) fieldKnown = true;
    }
    if (!fieldKnown && !node->field.isEmpty()) {
        fieldCombo->addItem(node->field, node->field);
    }
    const int fieldIdx = fieldCombo->findData(node->field);
    if (fieldIdx >= 0) fieldCombo->setCurrentIndex(fieldIdx);

    auto* opCombo = new QComboBox(container);
    opCombo->setAccessibleName(tr("Condition operator"));
    const auto ops = operatorsForField(node->field);
    bool opKnown = false;
    for (const auto& pair : ops) {
        opCombo->addItem(pair.second, pair.first);
        if (pair.first == node->op) opKnown = true;
    }
    if (!opKnown && !node->op.isEmpty()) {
        opCombo->addItem(node->op, node->op);
    }
    const int opIdx = opCombo->findData(node->op);
    if (opIdx >= 0) opCombo->setCurrentIndex(opIdx);

    row->addWidget(fieldCombo);
    row->addWidget(opCombo);

    if (isBoolField(node->field)) {
        auto* boolCombo = new QComboBox(container);
        boolCombo->setAccessibleName(tr("Condition value"));
        boolCombo->addItem(tr("Yes (has attachment)"), QStringLiteral("true"));
        boolCombo->addItem(tr("No (no attachment)"), QStringLiteral("false"));
        boolCombo->setCurrentIndex(node->value == QLatin1String("false") ? 1 : 0);
        connect(boolCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this, path, boolCombo](int) {
                    if (DraftNode* target = nodeAt(path)) {
                        target->value = boolCombo->currentData().toString();
                        emit changed();
                    }
                });
        row->addWidget(boolCombo, 1);
    } else if (isNumericField(node->field)) {
        auto* spin = new QSpinBox(container);
        spin->setAccessibleName(tr("Condition value"));
        spin->setRange(0, 1000000);
        bool ok = false;
        const int parsed = node->value.trimmed().toInt(&ok);
        spin->setValue(ok ? std::max(0, parsed) : 0);
        connect(spin, qOverload<int>(&QSpinBox::valueChanged), this, [this, path](int value) {
            if (DraftNode* target = nodeAt(path)) {
                target->value = QString::number(value);
                emit changed();
            }
        });
        row->addWidget(spin, 1);
    } else {
        auto* valueEdit = new QLineEdit(node->value, container);
        valueEdit->setAccessibleName(tr("Condition value"));
        if (node->op == QLatin1String("in_domain")) {
            valueEdit->setPlaceholderText(tr("example.com"));
        } else if (node->op == QLatin1String("matches")) {
            valueEdit->setPlaceholderText(tr("Regular expression"));
        } else if (node->field == kAiField) {
            valueEdit->setPlaceholderText(tr("Describe the posts, such as: a new software release"));
            valueEdit->setToolTip(
                tr("The AI you set up in Settings reads each new post and decides. "
                   "Nothing is checked while AI is off."));
        } else {
            valueEdit->setPlaceholderText(tr("Value"));
        }
        connect(valueEdit, &QLineEdit::textChanged, this, [this, path](const QString& text) {
            if (DraftNode* target = nodeAt(path)) {
                target->value = text;
                emit changed();
            }
        });
        row->addWidget(valueEdit, 1);
    }

    // An AI condition takes a description and nothing else.
    if (!isBoolField(node->field) && !isNumericField(node->field) && node->field != kAiField) {
        auto* caseCheck = new QCheckBox(tr("Aa"), container);
        caseCheck->setToolTip(tr("Case sensitive"));
        caseCheck->setAccessibleName(tr("Case sensitive"));
        caseCheck->setChecked(node->caseSensitive);
        connect(caseCheck, &QCheckBox::toggled, this, [this, path](bool checked) {
            if (DraftNode* target = nodeAt(path)) {
                target->caseSensitive = checked;
                emit changed();
            }
        });
        row->addWidget(caseCheck);
    }

    connect(fieldCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, path, fieldCombo](int) {
                if (DraftNode* target = nodeAt(path)) {
                    const QString nextField = fieldCombo->currentData().toString();
                    target->field = nextField;
                    if (nextField == kAiField) target->caseSensitive = false;
                    if (!isTextOpValidForField(nextField, target->op)) {
                        target->op = defaultOpForField(nextField);
                    }
                    if (isBoolField(nextField) || isNumericField(nextField)) {
                        target->value = defaultValueForField(nextField);
                    }
                    rebuild();
                    emit changed();
                }
            });

    connect(opCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, path, opCombo](int) {
                if (DraftNode* target = nodeAt(path)) {
                    target->op = opCombo->currentData().toString();
                    rebuild();
                    emit changed();
                }
            });

    auto* removeBtn = new QPushButton(tr("×"), container);
    removeBtn->setAccessibleName(tr("Remove condition"));
    removeBtn->setAutoDefault(false);
    removeBtn->setFixedWidth(28);
    removeBtn->setProperty("compact", true);
    removeBtn->setToolTip(tr("Remove condition"));
    connect(removeBtn, &QPushButton::clicked, this, [this, path] {
        QVector<int> parentPath = path;
        const int childIndex = parentPath.takeLast();
        if (DraftNode* parentNode = nodeAt(parentPath)) {
            if (childIndex >= 0 && childIndex < static_cast<int>(parentNode->children.size())) {
                parentNode->children.removeAt(childIndex);
                rebuild();
                emit changed();
            }
        }
    });
    row->addWidget(removeBtn);
    vbox->addLayout(row);

    auto* errLabel = new QLabel(container);
    errLabel->setWordWrap(true);
    errLabel->setStyleSheet(QStringLiteral("QLabel { color: %1; border: none; background: none; }")
                                .arg(theme.danger.name()));
    errLabel->hide();
    errorLabels_.append({path, errLabel});
    vbox->addWidget(errLabel);

    return container;
}

void RuleTreeEditor::updateErrorLabels() {
    for (const auto& entry : std::as_const(errorLabels_)) {
        const bool match = hasError_ && entry.first == errorPath_;
        entry.second->setText(match ? errorMessage_ : QString());
        entry.second->setVisible(match);
    }
}

void RuleTreeEditor::applyTheme() {
    rebuild();
}

}  // namespace tide::ui
