// A rounded search box that reports what was typed after a short pause.
#pragma once

#include <QLineEdit>
#include <QTimer>

namespace tide::ui {

class ThemeManager;

class SearchField : public QLineEdit {
    Q_OBJECT

public:
    SearchField(const QString& placeholder, const ThemeManager* theme, QWidget* parent = nullptr);

signals:
    // The trimmed text, 200 ms after the last keystroke; at once on Return and when cleared.
    void searchChanged(const QString& text);
    // Escape was pressed in an empty field; the first Escape clears the text.
    void escaped();

protected:
    void keyPressEvent(QKeyEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void applyTheme();
    void report();

    const ThemeManager* theme_;
    QTimer timer_;
    QString reported_;
};

}  // namespace tide::ui
