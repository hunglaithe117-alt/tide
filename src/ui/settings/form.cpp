#include "ui/settings/form.h"

#include <QFontMetrics>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPainter>
#include <QScrollArea>
#include <QTimeEdit>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <utility>

#include "services/settings_store.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {

constexpr int kRowPadding = 14;
constexpr int kRowHeight = 44;
constexpr double kBoxRadius = 11;

QFont sized(const QWidget* widget, int pixels, QFont::Weight weight = QFont::Normal) {
    QFont font = widget->font();
    font.setPixelSize(pixels);
    font.setWeight(weight);
    return font;
}

void repaintOnThemeChange(QWidget* widget, const ThemeManager* theme) {
    if (theme != nullptr) {
        QObject::connect(theme, &ThemeManager::changed, widget, qOverload<>(&QWidget::update));
    }
}

}  // namespace

QLabel* mutedLabel(const QString& text, QWidget* parent, int pixelSize) {
    auto* label = new QLabel(text, parent);
    label->setForegroundRole(QPalette::PlaceholderText);
    label->setFont(sized(label, pixelSize));
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    return label;
}

void setErrorText(QLabel* label, const QString& text, const ThemeManager* theme) {
    label->setText(text);
    label->setVisible(!text.isEmpty());
    label->setStyleSheet(QStringLiteral("color: %1;").arg(themeOf(theme).danger.name()));
}

// ---- Switch

Switch::Switch(const ThemeManager* theme, QWidget* parent) : QAbstractButton(parent), theme_(theme) {
    setCheckable(true);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    setFocusPolicy(Qt::TabFocus);
    setCursor(Qt::PointingHandCursor);
    repaintOnThemeChange(this, theme_);
}

QSize Switch::sizeHint() const {
    return {42, 26};
}

void Switch::paintEvent(QPaintEvent*) {
    const Theme& theme = themeOf(theme_);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    if (!isEnabled()) painter.setOpacity(0.45);
    const QRectF track(3, 3, width() - 6, height() - 6);
    painter.setPen(isChecked() ? QPen(Qt::NoPen) : QPen(theme.muted, 1));
    painter.setBrush(isChecked() ? theme.accent : theme.raised);
    painter.drawRoundedRect(track, track.height() / 2, track.height() / 2);

    const double side = track.height() - 5;
    const double x = isChecked() ? track.right() - side - 2.5 : track.left() + 2.5;
    painter.setPen(Qt::NoPen);
    painter.setBrush(isChecked() ? theme.onAccent : theme.muted);
    painter.drawEllipse(QRectF(x, track.top() + 2.5, side, side));

    if (hasFocus()) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(theme.accent, 2));
        painter.drawRoundedRect(QRectF(rect()).adjusted(1, 1, -1, -1), height() / 2.0,
                                height() / 2.0);
    }
}

// ---- ChoiceBox

void ChoiceBox::selectValue(const QVariant& value,
                            const std::function<QString(const QVariant&)>& format) {
    int index = findData(value);
    if (index < 0) {
        addItem(format(value), value);
        index = count() - 1;
    }
    setCurrentIndex(index);
}

void ChoiceBox::wheelEvent(QWheelEvent* event) {
    event->ignore();
}

// ---- SettingsRow

SettingsRow::SettingsRow(const QString& title, const QString& detail, QWidget* control,
                         QWidget* parent)
    : QWidget(parent), title_(new QLabel(title, this)), detail_(mutedLabel(detail, this)) {
    title_->setFont(sized(title_, 13));
    title_->setWordWrap(true);
    title_->setTextFormat(Qt::PlainText);
    title_->setVisible(!title.isEmpty());
    detail_->setVisible(!detail.isEmpty());

    auto* texts = new QVBoxLayout;
    texts->setSpacing(2);
    texts->addWidget(title_);
    texts->addWidget(detail_);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(kRowPadding, 9, kRowPadding, 9);
    layout->setSpacing(14);
    layout->addLayout(texts, 1);
    if (control != nullptr) {
        layout->addWidget(control, 0, Qt::AlignVCenter);
        if (control->accessibleName().isEmpty()) control->setAccessibleName(title);
        if (control->accessibleDescription().isEmpty()) control->setAccessibleDescription(detail);
    }
    setMinimumHeight(kRowHeight);
}

void SettingsRow::setTitle(const QString& title) {
    title_->setText(title);
    title_->setVisible(!title.isEmpty());
}

void SettingsRow::setDetail(const QString& detail) {
    detail_->setText(detail);
    detail_->setVisible(!detail.isEmpty());
}

QString SettingsRow::detail() const {
    return detail_->text();
}

// ---- LinkRow

LinkRow::LinkRow(Icon icon, const QString& title, const ThemeManager* theme, QWidget* parent)
    : QAbstractButton(parent), icon_(icon), theme_(theme) {
    setText(title);
    setAccessibleName(title);
    setFont(sized(this, 13));
    setFocusPolicy(Qt::TabFocus);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    repaintOnThemeChange(this, theme_);
}

void LinkRow::setSummary(const QString& summary) {
    summary_ = summary;
    setAccessibleDescription(summary);
    update();
}

QSize LinkRow::sizeHint() const {
    return {240, kRowHeight};
}

void LinkRow::paintEvent(QPaintEvent*) {
    const Theme& theme = themeOf(theme_);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF inner = QRectF(rect()).adjusted(4, 4, -4, -4);
    if (underMouse() || isDown()) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(isDown() ? theme.selection : theme.raised);
        painter.drawRoundedRect(inner, 8, 8);
    }
    const double middle = height() / 2.0;
    paintIcon(&painter, icon_, QRectF(kRowPadding, middle - 9, 18, 18), theme.accent);
    paintIcon(&painter, Icon::Chevron, QRectF(width() - kRowPadding - 12, middle - 6, 12, 12),
              theme.muted);

    const QFontMetrics metrics(font());
    const int summaryWidth = metrics.horizontalAdvance(summary_);
    QRect text = rect().adjusted(kRowPadding + 30, 0, -(kRowPadding + 20), 0);
    painter.setFont(font());
    painter.setPen(theme.muted);
    painter.drawText(text, Qt::AlignRight | Qt::AlignVCenter, summary_);
    text.setRight(text.right() - summaryWidth - 10);
    painter.setPen(theme.text);
    painter.drawText(text, Qt::AlignLeft | Qt::AlignVCenter,
                     metrics.elidedText(this->text(), Qt::ElideRight, text.width()));
    if (hasFocus()) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(theme.accent, 2));
        painter.drawRoundedRect(inner, 8, 8);
    }
}

void LinkRow::enterEvent(QEnterEvent* event) {
    QAbstractButton::enterEvent(event);
    update();
}

void LinkRow::leaveEvent(QEvent* event) {
    QAbstractButton::leaveEvent(event);
    update();
}

// ---- SettingsGroup

class SettingsGroup::Box : public QWidget {
public:
    Box(const ThemeManager* theme, QWidget* parent) : QWidget(parent), theme_(theme) {
        layout_ = new QVBoxLayout(this);
        layout_->setContentsMargins(0, 1, 0, 1);
        layout_->setSpacing(1);
        repaintOnThemeChange(this, theme_);
    }

    QVBoxLayout* rows() const { return layout_; }

protected:
    void paintEvent(QPaintEvent*) override {
        const Theme& theme = themeOf(theme_);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(theme.border, 1));
        painter.setBrush(theme.surface);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), kBoxRadius,
                                kBoxRadius);
        painter.setRenderHint(QPainter::Antialiasing, false);
        bool first = true;
        for (int index = 0; index < layout_->count(); ++index) {
            const QWidget* row = layout_->itemAt(index)->widget();
            if (row == nullptr || row->isHidden()) continue;
            if (!first) painter.drawLine(kRowPadding, row->y() - 1, width() - 1, row->y() - 1);
            first = false;
        }
    }

private:
    const ThemeManager* theme_;
    QVBoxLayout* layout_;
};

SettingsGroup::SettingsGroup(const QString& heading, const ThemeManager* theme, QWidget* parent)
    : QWidget(parent), box_(new Box(theme, this)), note_(mutedLabel({}, this)) {
    note_->setVisible(false);
    note_->setContentsMargins(kRowPadding, 0, kRowPadding, 0);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    if (!heading.isEmpty()) {
        QLabel* label = mutedLabel(heading, this);
        label->setFont(sized(label, 12, QFont::DemiBold));
        label->setContentsMargins(kRowPadding, 0, kRowPadding, 0);
        layout->addWidget(label);
        setAccessibleName(heading);
    }
    layout->addWidget(box_);
    layout->addWidget(note_);
}

void SettingsGroup::addRow(QWidget* row) {
    box_->rows()->addWidget(row);
}

SettingsRow* SettingsGroup::addRow(const QString& title, const QString& detail, QWidget* control) {
    auto* row = new SettingsRow(title, detail, control);
    addRow(row);
    return row;
}

void SettingsGroup::removeRow(QWidget* row) {
    box_->rows()->removeWidget(row);
    row->hide();
    row->deleteLater();
}

void SettingsGroup::clearRows() {
    while (box_->rows()->count() > 0) {
        QWidget* row = box_->rows()->itemAt(0)->widget();
        removeRow(row);
    }
}

void SettingsGroup::setNote(const QString& note) {
    note_->setText(note);
    note_->setVisible(!note.isEmpty());
}

// ---- SettingBinder

namespace {

// A null QString is stored as SQL NULL, which the settings table refuses: the choice would undo
// itself. An empty string means the same and is kept.
QString storable(const QString& text) { return text.isNull() ? QStringLiteral("") : text; }

}  // namespace

SettingBinder::SettingBinder(services::SettingsStore* settings, const ThemeManager* theme,
                             QObject* parent)
    : QObject(parent), settings_(settings), theme_(theme) {}

void SettingBinder::watch(const QString& key, QObject* owner,
                          std::function<void(const QVariant&)> apply) {
    if (settings_ == nullptr) return;
    apply(settings_->value(key));
    connect(settings_, &services::SettingsStore::settingChanged, owner,
            [key, apply = std::move(apply)](const QString& changed, const QVariant& value) {
                if (changed == key) apply(value);
            });
}

Switch* SettingBinder::toggle(const QString& key, QWidget* parent) {
    auto* control = new Switch(theme_, parent);
    control->setEnabled(settings_ != nullptr);
    control->setObjectName(key);
    watch(key, control, [control](const QVariant& value) { control->setChecked(value.toBool()); });
    // toggled() also fires for the assignment above; storing the same value again is harmless but
    // would echo, so only the user's click writes.
    connect(control, &QAbstractButton::clicked, this,
            [this, key](bool on) { settings_->set(key, on); });
    return control;
}

ChoiceBox* SettingBinder::choice(const QString& key, const QVector<QVariant>& values,
                                 const Format& format, QWidget* parent) {
    auto* control = new ChoiceBox(parent);
    control->setEnabled(settings_ != nullptr);
    control->setObjectName(key);
    for (const QVariant& value : values) control->addItem(format(value), value);
    watch(key, control,
          [control, format](const QVariant& value) { control->selectValue(value, format); });
    connect(control, &QComboBox::activated, this, [this, key, control] {
        QVariant value = control->currentData();
        if (value.typeId() == QMetaType::QString) value = storable(value.toString());
        settings_->set(key, value);
    });
    return control;
}

QWidget* SettingBinder::text(const QString& key, const QString& placeholder, QWidget* parent) {
    auto* control = new QLineEdit(parent);
    control->setEnabled(settings_ != nullptr);
    control->setObjectName(key);
    control->setPlaceholderText(placeholder);
    control->setMinimumWidth(200);
    watch(key, control, [control](const QVariant& value) {
        if (control->text() != value.toString()) control->setText(value.toString());
    });
    connect(control, &QLineEdit::editingFinished, this, [this, key, control] {
        const QString text = storable(control->text().trimmed());
        if (settings_->value(key).toString() != text) settings_->set(key, text);
    });
    return control;
}

QWidget* SettingBinder::clock(const QString& key, QWidget* parent) {
    auto* control = new QTimeEdit(parent);
    control->setEnabled(settings_ != nullptr);
    control->setObjectName(key);
    control->setDisplayFormat(QStringLiteral("HH:mm"));
    control->setButtonSymbols(QAbstractSpinBox::NoButtons);
    control->setAlignment(Qt::AlignCenter);
    control->setFixedWidth(76);
    watch(key, control, [control](const QVariant& value) {
        control->setTime(QTime::fromString(value.toString(), QStringLiteral("HH:mm")));
    });
    connect(control, &QAbstractSpinBox::editingFinished, this, [this, key, control] {
        settings_->set(key, control->time().toString(QStringLiteral("HH:mm")));
    });
    return control;
}

// ---- SettingsColumn

SettingsColumn::SettingsColumn(const QString& title, const QString& backName,
                               const ThemeManager* theme, QWidget* parent)
    : QWidget(parent), theme_(theme) {
    repaintOnThemeChange(this, theme_);

    auto* content = new QWidget;
    content->setMaximumWidth(kSettingsColumnWidth);
    content->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    column_ = new QVBoxLayout(content);
    column_->setContentsMargins(0, 22, 0, 32);
    column_->setSpacing(18);

    auto* header = new QHBoxLayout;
    header->setSpacing(4);
    if (!backName.isEmpty()) {
        auto* back = new IconButton(Icon::Back, tr("Back to %1").arg(backName), theme, content);
        back->setObjectName(QStringLiteral("back"));
        connect(back, &QAbstractButton::clicked, this, &SettingsColumn::backRequested);
        header->addWidget(back);
    }
    auto* heading = new QLabel(title, content);
    heading->setFont(sized(heading, 20, QFont::DemiBold));
    header->addWidget(heading, 1);
    column_->addLayout(header);
    column_->addStretch();

    auto* holder = new QWidget;
    auto* centred = new QHBoxLayout(holder);
    centred->setContentsMargins(16, 0, 16, 0);
    centred->addStretch(1);
    centred->addWidget(content, 1000);
    centred->addStretch(1);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setFocusPolicy(Qt::NoFocus);
    scroll->viewport()->setAutoFillBackground(false);
    holder->setAutoFillBackground(false);
    scroll->setWidget(holder);
    holder->setAutoFillBackground(false);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(scroll);
}

void SettingsColumn::add(QWidget* widget) {
    column_->insertWidget(column_->count() - 1, widget);  // Before the stretch.
}

SettingsGroup* SettingsColumn::addGroup(const QString& heading) {
    auto* group = new SettingsGroup(heading, theme_);
    add(group);
    return group;
}

void SettingsColumn::paintEvent(QPaintEvent*) {
    QPainter(this).fillRect(rect(), themeOf(theme_).rail);
}

}  // namespace tide::ui
