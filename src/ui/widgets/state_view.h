// What a pane shows instead of content: empty, loading, error or offline.
#pragma once

#include <QTimer>
#include <QWidget>

class QLabel;
class QPushButton;

namespace tide::ui {

class ThemeManager;

class StateView : public QWidget {
    Q_OBJECT

public:
    enum class State { Empty, Loading, Error, Offline };

    explicit StateView(const ThemeManager* theme, QWidget* parent = nullptr);

    // An empty `action` hides its button.
    void setState(State state, const QString& title, const QString& detail = {},
                  const QString& action = {}, const QString& secondAction = {});
    State state() const { return state_; }
    QString title() const;
    QString detail() const;
    bool isSpinning() const { return spinner_.isActive(); }

signals:
    void actionTriggered();
    void secondActionTriggered();

protected:
    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void applyTheme();
    void updateSpinner();

    const ThemeManager* theme_;
    State state_ = State::Empty;
    QWidget* mark_;
    QLabel* title_;
    QLabel* detail_;
    QPushButton* action_;
    QPushButton* secondAction_;
    QTimer spinner_;
    int angle_ = 0;
};

}  // namespace tide::ui
