// Visual condition-tree editor for RuleDraft::match (nested All / Any / None groups + adaptive
// field / operator / value rows).
#pragma once

#include <QPair>
#include <QString>
#include <QVector>
#include <QWidget>

#include "ui/rules/rule_draft.h"

class QLabel;
class QVBoxLayout;

namespace tide::ui {

class ThemeManager;

class RuleTreeEditor : public QWidget {
    Q_OBJECT

public:
    explicit RuleTreeEditor(const ThemeManager* theme = nullptr, QWidget* parent = nullptr);

    void setDraftNode(const DraftNode& root);
    const DraftNode& draftNode() const { return root_; }

    // Highlights a specific condition or group node with an inline compiler message.
    void setErrorAt(const QVector<int>& nodePath, const QString& message);
    void clearErrors();

signals:
    void changed();

private:
    DraftNode* nodeAt(const QVector<int>& path);
    QWidget* buildGroupWidget(const QVector<int>& path, int depth);
    QWidget* buildConditionWidget(const QVector<int>& path);
    void rebuild();
    void updateErrorLabels();
    void applyTheme();

    const ThemeManager* theme_ = nullptr;
    DraftNode root_ = DraftNode::group(DraftNode::Kind::All);
    QVBoxLayout* rootLayout_ = nullptr;
    QVector<QPair<QVector<int>, QLabel*>> errorLabels_;
    bool hasError_ = false;
    QVector<int> errorPath_;
    QString errorMessage_;
};

}  // namespace tide::ui
