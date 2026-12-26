// A row of text tabs; the current one has an accent underline.
#pragma once

#include <QVector>
#include <QWidget>

class QAbstractButton;
class QButtonGroup;
class QHBoxLayout;

namespace tide::ui {

class ThemeManager;

class TabStrip : public QWidget {
    Q_OBJECT

public:
    explicit TabStrip(const ThemeManager* theme, QWidget* parent = nullptr);

    int addTab(const QString& text);
    void setTabText(int index, const QString& text);
    QString tabText(int index) const;
    int count() const;
    int currentIndex() const;

public slots:
    // Emits currentChanged() only when the index changes.
    void setCurrentIndex(int index);

signals:
    void currentChanged(int index);

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    const ThemeManager* theme_;
    QHBoxLayout* layout_;
    QButtonGroup* group_;
    int current_ = -1;
};

}  // namespace tide::ui
