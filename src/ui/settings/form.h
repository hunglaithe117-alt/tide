// Building blocks of the settings screens: rounded groups of rows with a control on the right.
//
// Colours come from the application palette (see widgets/app_style.h) and the theme tokens, so
// everything follows a theme change by itself.
#pragma once

#include <QAbstractButton>
#include <QComboBox>
#include <QLabel>
#include <QString>
#include <QVariant>
#include <QVector>
#include <QWidget>

#include <functional>

#include "ui/widgets/icon.h"

class QHBoxLayout;
class QVBoxLayout;

namespace tide::services {
class SettingsStore;
}

namespace tide::ui {

class ThemeManager;

inline constexpr int kSettingsColumnWidth = 430;

// Text in the secondary colour. Wraps.
QLabel* mutedLabel(const QString& text, QWidget* parent = nullptr, int pixelSize = 12);
// Shows `text` in the danger colour, or hides the label when it is empty.
void setErrorText(QLabel* label, const QString& text, const ThemeManager* theme);

// An on/off switch.
class Switch : public QAbstractButton {
    Q_OBJECT

public:
    explicit Switch(const ThemeManager* theme, QWidget* parent = nullptr);

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    const ThemeManager* theme_;
};

// A drop-down that ignores the scroll wheel, so scrolling the page cannot change a setting.
class ChoiceBox : public QComboBox {
    Q_OBJECT

public:
    using QComboBox::QComboBox;

    // Selects the entry with this data. A value that has no entry gets one, labelled by `format`.
    void selectValue(const QVariant& value, const std::function<QString(const QVariant&)>& format);

protected:
    void wheelEvent(QWheelEvent* event) override;
};

// One line of a group: a title, an optional explanation and an optional control.
class SettingsRow : public QWidget {
    Q_OBJECT

public:
    // `control` gets `title` as its accessible name unless it already has one.
    SettingsRow(const QString& title, const QString& detail, QWidget* control,
                QWidget* parent = nullptr);

    void setTitle(const QString& title);
    void setDetail(const QString& detail);
    QString detail() const;

private:
    QLabel* title_;
    QLabel* detail_;
};

// A row that opens another page.
class LinkRow : public QAbstractButton {
    Q_OBJECT

public:
    LinkRow(Icon icon, const QString& title, const ThemeManager* theme, QWidget* parent = nullptr);

    // Short text before the arrow, such as "On" or "3 rules".
    void setSummary(const QString& summary);
    QString summary() const { return summary_; }

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    Icon icon_;
    QString summary_;
    const ThemeManager* theme_;
};

// A rounded box around rows, with an optional heading above and a note below.
class SettingsGroup : public QWidget {
    Q_OBJECT

public:
    SettingsGroup(const QString& heading, const ThemeManager* theme, QWidget* parent = nullptr);

    // Rows are separated by hairlines. The group takes ownership.
    void addRow(QWidget* row);
    SettingsRow* addRow(const QString& title, const QString& detail, QWidget* control);
    void removeRow(QWidget* row);
    void clearRows();
    void setNote(const QString& note);

private:
    class Box;

    Box* box_;
    QLabel* note_;
};

// Ties controls to rows of the settings schema, in both directions: a change made elsewhere shows
// up in the control. A null store leaves the controls disabled.
class SettingBinder : public QObject {
    Q_OBJECT

public:
    using Format = std::function<QString(const QVariant&)>;

    SettingBinder(services::SettingsStore* settings, const ThemeManager* theme, QObject* parent);

    Switch* toggle(const QString& key, QWidget* parent = nullptr);
    // `values` are offered in this order; `format` labels them and any other stored value.
    ChoiceBox* choice(const QString& key, const QVector<QVariant>& values, const Format& format,
                      QWidget* parent = nullptr);
    // Text saved when editing ends. `placeholder` explains an empty value.
    QWidget* text(const QString& key, const QString& placeholder, QWidget* parent = nullptr);
    // A "HH:MM" time.
    QWidget* clock(const QString& key, QWidget* parent = nullptr);

    // Calls `apply` with the current value now and whenever it changes, while `owner` lives.
    void watch(const QString& key, QObject* owner, std::function<void(const QVariant&)> apply);

private:
    services::SettingsStore* settings_;
    const ThemeManager* theme_;
};

// A scrolling page: a title, then groups in one centred column.
class SettingsColumn : public QWidget {
    Q_OBJECT

public:
    // `backName` names the page the back button returns to; empty shows no button.
    SettingsColumn(const QString& title, const QString& backName, const ThemeManager* theme,
                   QWidget* parent = nullptr);

    void add(QWidget* widget);
    SettingsGroup* addGroup(const QString& heading = {});

signals:
    void backRequested();

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    const ThemeManager* theme_;
    QVBoxLayout* column_;
};

}  // namespace tide::ui
