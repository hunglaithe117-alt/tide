#include "ui/widgets/tab_strip.h"

#include <QAbstractButton>
#include <QButtonGroup>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QPainter>

#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {

constexpr int kTabHeight = 34;
constexpr int kTabPadding = 10;

class TabButton : public QAbstractButton {
public:
    TabButton(const QString& text, const ThemeManager* theme, QWidget* parent)
        : QAbstractButton(parent), theme_(theme) {
        setText(text);
        setCheckable(true);
        setFocusPolicy(Qt::TabFocus);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    }

    QSize sizeHint() const override {
        QFont bold = font();
        bold.setWeight(QFont::DemiBold);
        return {QFontMetrics(bold).horizontalAdvance(text()) + 2 * kTabPadding, kTabHeight};
    }
    QSize minimumSizeHint() const override { return {40, kTabHeight}; }

protected:
    void keyPressEvent(QKeyEvent* event) override {
        if (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right) {
            event->ignore();
            return;
        }
        QAbstractButton::keyPressEvent(event);
    }

    void paintEvent(QPaintEvent*) override {
        const Theme& theme = themeOf(theme_);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QFont tabFont = font();
        if (isChecked()) tabFont.setWeight(QFont::DemiBold);
        painter.setFont(tabFont);
        painter.setPen(isChecked() ? theme.accent : underMouse() ? theme.text : theme.muted);
        const QRect textRect = rect().adjusted(2, 0, -2, 0);
        painter.drawText(textRect, Qt::AlignCenter,
                         painter.fontMetrics().elidedText(text(), Qt::ElideRight,
                                                          textRect.width()));
        if (isChecked()) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(theme.accent);
            painter.drawRoundedRect(QRectF(6, height() - 3, width() - 12, 3), 1.5, 1.5);
        }
        if (hasFocus()) {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(theme.accent, 1.5));
            painter.drawRoundedRect(QRectF(rect()).adjusted(2, 3, -2, -6), 5, 5);
        }
    }

private:
    const ThemeManager* theme_;
};

}  // namespace

TabStrip::TabStrip(const ThemeManager* theme, QWidget* parent)
    : QWidget(parent), theme_(theme), layout_(new QHBoxLayout(this)),
      group_(new QButtonGroup(this)) {
    layout_->setContentsMargins(0, 0, 0, 0);
    layout_->setSpacing(4);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    connect(group_, &QButtonGroup::idClicked, this, &TabStrip::setCurrentIndex);
    if (theme_ != nullptr) {
        connect(theme_, &ThemeManager::changed, this, qOverload<>(&QWidget::update));
    }
}

int TabStrip::addTab(const QString& text) {
    const int index = count();
    auto* button = new TabButton(text, theme_, this);
    group_->addButton(button, index);
    layout_->addWidget(button);
    if (current_ < 0) {
        current_ = 0;
        button->setChecked(true);
    }
    return index;
}

void TabStrip::setTabText(int index, const QString& text) {
    QAbstractButton* button = group_->button(index);
    if (button == nullptr || button->text() == text) return;
    button->setText(text);
    button->updateGeometry();
}

QString TabStrip::tabText(int index) const {
    const QAbstractButton* button = group_->button(index);
    return button != nullptr ? button->text() : QString();
}

int TabStrip::count() const {
    return static_cast<int>(group_->buttons().size());
}

int TabStrip::currentIndex() const {
    return current_;
}

void TabStrip::setCurrentIndex(int index) {
    QAbstractButton* button = group_->button(index);
    if (button == nullptr || index == current_) return;
    current_ = index;
    button->setChecked(true);
    emit currentChanged(index);
}

void TabStrip::keyPressEvent(QKeyEvent* event) {
    const int step = event->key() == Qt::Key_Right ? 1 : event->key() == Qt::Key_Left ? -1 : 0;
    QAbstractButton* next = step == 0 ? nullptr : group_->button(current_ + step);
    if (next == nullptr) {
        QWidget::keyPressEvent(event);
        return;
    }
    next->setFocus(Qt::TabFocusReason);
    setCurrentIndex(current_ + step);
}

}  // namespace tide::ui
