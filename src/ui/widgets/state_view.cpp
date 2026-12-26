#include "ui/widgets/state_view.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>

#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {

constexpr int kMarkSide = 36;
constexpr int kSpinnerStepMs = 60;

Icon iconOf(StateView::State state) {
    switch (state) {
        case StateView::State::Error: return Icon::Warning;
        case StateView::State::Offline: return Icon::Offline;
        case StateView::State::Empty:
        case StateView::State::Loading: break;
    }
    return Icon::Newspaper;
}

}  // namespace

StateView::StateView(const ThemeManager* theme, QWidget* parent)
    : QWidget(parent), theme_(theme), mark_(new QWidget(this)), title_(new QLabel(this)),
      detail_(new QLabel(this)), action_(new QPushButton(this)),
      secondAction_(new QPushButton(this)) {
    mark_->setFixedSize(kMarkSide, kMarkSide);
    title_->setAlignment(Qt::AlignCenter);
    title_->setWordWrap(true);
    // Both can quote a search or a name, which must not be read as markup.
    title_->setTextFormat(Qt::PlainText);
    detail_->setTextFormat(Qt::PlainText);
    detail_->setAlignment(Qt::AlignCenter);
    detail_->setWordWrap(true);
    action_->setDefault(true);
    connect(action_, &QPushButton::clicked, this, &StateView::actionTriggered);
    connect(secondAction_, &QPushButton::clicked, this, &StateView::secondActionTriggered);

    auto* buttons = new QHBoxLayout;
    buttons->addStretch();
    buttons->addWidget(action_);
    buttons->addWidget(secondAction_);
    buttons->addStretch();

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 20, 20, 20);
    layout->setSpacing(8);
    layout->addStretch();
    layout->addWidget(mark_, 0, Qt::AlignHCenter);
    layout->addWidget(title_);
    layout->addWidget(detail_);
    layout->addSpacing(6);
    layout->addLayout(buttons);
    layout->addStretch();

    spinner_.setInterval(kSpinnerStepMs);
    connect(&spinner_, &QTimer::timeout, this, [this] {
        angle_ = (angle_ + 24) % 360;
        update(mark_->geometry());
    });
    if (theme_ != nullptr) {
        connect(theme_, &ThemeManager::changed, this, &StateView::applyTheme);
        connect(theme_, &ThemeManager::reducedMotionChanged, this, [this] {
            updateSpinner();
            update();
        });
    }
    applyTheme();
    setState(State::Empty, {});
}

void StateView::setState(State state, const QString& title, const QString& detail,
                         const QString& action, const QString& secondAction) {
    state_ = state;
    title_->setText(title);
    detail_->setText(detail);
    detail_->setVisible(!detail.isEmpty());
    action_->setText(action);
    action_->setVisible(!action.isEmpty());
    secondAction_->setText(secondAction);
    secondAction_->setVisible(!secondAction.isEmpty());
    setAccessibleName(detail.isEmpty() ? title : title + QStringLiteral(". ") + detail);
    updateSpinner();
    update();
}

QString StateView::title() const {
    return title_->text();
}

QString StateView::detail() const {
    return detail_->text();
}

void StateView::applyTheme() {
    const Theme& theme = themeOf(theme_);
    title_->setStyleSheet(QStringLiteral("color: %1; font-size: 16px; font-weight: 600;")
                                  .arg(theme.text.name()));
    detail_->setStyleSheet(QStringLiteral("color: %1;").arg(theme.muted.name()));
    update();
}

void StateView::updateSpinner() {
    // With Reduce Motion on, the ring stands still; the words say that work is going on.
    if (state_ == State::Loading && isVisible() && !ThemeManager::reducedMotion()) {
        spinner_.start();
    } else {
        spinner_.stop();
    }
}

void StateView::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    updateSpinner();
}

void StateView::hideEvent(QHideEvent* event) {
    QWidget::hideEvent(event);
    updateSpinner();
}

void StateView::paintEvent(QPaintEvent*) {
    const Theme& theme = themeOf(theme_);
    QPainter painter(this);
    const QRectF rect = mark_->geometry();
    if (state_ != State::Loading) {
        paintIcon(&painter, iconOf(state_), rect,
                  state_ == State::Error ? theme.danger : theme.muted);
        return;
    }
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF ring = rect.adjusted(6, 6, -6, -6);
    painter.setPen(QPen(theme.border, 3));
    painter.drawEllipse(ring);
    painter.setPen(QPen(theme.accent, 3, Qt::SolidLine, Qt::RoundCap));
    painter.drawArc(ring, -angle_ * 16, 90 * 16);
}

}  // namespace tide::ui
