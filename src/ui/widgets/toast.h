// A short message over the bottom of a widget, with an optional action such as Undo.
#pragma once

#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

class QLabel;
class QPushButton;

namespace tide::ui {

class ThemeManager;

class Toast : public QWidget {
    Q_OBJECT

public:
    // Stays at the bottom of `host`, which owns it.
    Toast(const ThemeManager* theme, QWidget* host);

    // Replaces the current message; its expired() is emitted first. With `countdown` the seconds
    // left are shown next to the action.
    void showMessage(const QString& text, const QString& action = {}, int durationMs = 4000,
                     bool countdown = false);
    // Hides without emitting expired().
    void dismiss();
    QString text() const;

signals:
    void actionTriggered();
    // The message went away without its action being used.
    void expired();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void applyTheme();
    void place();
    void tick();

    const ThemeManager* theme_;
    QLabel* label_;
    QPushButton* action_;
    QTimer timer_;
    QElapsedTimer elapsed_;
    QString actionText_;
    int durationMs_ = 0;
    bool countdown_ = false;
    bool active_ = false;
};

}  // namespace tide::ui
