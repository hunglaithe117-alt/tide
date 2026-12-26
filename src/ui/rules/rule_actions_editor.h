// Visual editor for a rule's action list and stop-after-match toggle.
#pragma once

#include <QString>
#include <QVector>
#include <QWidget>

#include "ui/rules/rule_draft.h"

class QCheckBox;
class QLabel;
class QVBoxLayout;

namespace tide::ui {

class ThemeManager;

class RuleActionsEditor : public QWidget {
    Q_OBJECT

public:
    explicit RuleActionsEditor(const ThemeManager* theme = nullptr, QWidget* parent = nullptr);

    void setActions(const QVector<DraftAction>& actions, bool stop);
    const QVector<DraftAction>& actions() const { return actions_; }
    bool stopAfterMatch() const { return stop_; }

    // actionIndex < 0 displays the error on the action list header.
    void setErrorAt(int actionIndex, const QString& message);
    void clearErrors();

signals:
    void changed();

private:
    void rebuild();
    void updateErrorLabels();
    void applyTheme();

    const ThemeManager* theme_ = nullptr;
    QVector<DraftAction> actions_;
    bool stop_ = false;

    QVBoxLayout* rowsLayout_ = nullptr;
    QLabel* generalError_ = nullptr;
    QCheckBox* stopCheck_ = nullptr;
    QVector<QLabel*> rowErrors_;

    bool hasError_ = false;
    int errorIndex_ = -1;
    QString errorMessage_;
};

}  // namespace tide::ui
