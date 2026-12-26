#include "ui/widgets/toast.h"

#include <QAccessible>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>

#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {

constexpr int kMargin = 14;
constexpr int kTickMs = 250;

}  // namespace

Toast::Toast(const ThemeManager* theme, QWidget* host)
    : QWidget(host), theme_(theme), label_(new QLabel(this)), action_(new QPushButton(this)) {
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(14, 8, 8, 8);
    layout->setSpacing(10);
    layout->addWidget(label_, 1);
    layout->addWidget(action_);
    label_->setWordWrap(true);
    action_->setFlat(true);
    action_->setCursor(Qt::PointingHandCursor);
    hide();
    host->installEventFilter(this);

    timer_.setInterval(kTickMs);
    connect(&timer_, &QTimer::timeout, this, &Toast::tick);
    connect(action_, &QPushButton::clicked, this, [this] {
        dismiss();
        emit actionTriggered();
    });
    if (theme_ != nullptr) connect(theme_, &ThemeManager::changed, this, &Toast::applyTheme);
    applyTheme();
}

void Toast::applyTheme() {
    // The toast is inverted against the page so that it stands out in every theme.
    const Theme& theme = themeOf(theme_);
    label_->setStyleSheet(QStringLiteral("color: %1;").arg(theme.surface.name()));
    action_->setStyleSheet(
            QStringLiteral("QPushButton { color: %1; background: transparent; border: none; "
                           "font-weight: 600; padding: 4px 8px; }"
                           "QPushButton:focus { text-decoration: underline; }")
                    .arg(theme.surface.name()));
    update();
}

void Toast::showMessage(const QString& text, const QString& action, int durationMs,
                        bool countdown) {
    if (active_) emit expired();
    label_->setText(text);
    actionText_ = action;
    action_->setVisible(!action.isEmpty());
    durationMs_ = durationMs;
    countdown_ = countdown;
    active_ = true;
    elapsed_.start();
    timer_.start();
    tick();
    place();
    show();
    raise();
    setAccessibleName(text);
    QAccessibleEvent event(this, QAccessible::Alert);
    QAccessible::updateAccessibility(&event);
}

void Toast::dismiss() {
    active_ = false;
    timer_.stop();
    hide();
}

QString Toast::text() const {
    return label_->text();
}

void Toast::tick() {
    const qint64 left = durationMs_ - elapsed_.elapsed();
    if (left <= 0) {
        dismiss();
        emit expired();
        return;
    }
    action_->setText(countdown_ ? tr("%1 (%2)").arg(actionText_).arg((left + 999) / 1000)
                                : actionText_);
}

void Toast::place() {
    const QWidget* host = parentWidget();
    const int width = qMin(host->width() - 2 * kMargin, 380);
    const int height = qMax(layout()->heightForWidth(width), layout()->sizeHint().height());
    setGeometry((host->width() - width) / 2, host->height() - height - kMargin, width, height);
}

bool Toast::eventFilter(QObject* watched, QEvent* event) {
    if (watched == parentWidget() && event->type() == QEvent::Resize && active_) place();
    return QWidget::eventFilter(watched, event);
}

void Toast::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(themeOf(theme_).text);
    painter.drawRoundedRect(rect(), 9, 9);
}

}  // namespace tide::ui
