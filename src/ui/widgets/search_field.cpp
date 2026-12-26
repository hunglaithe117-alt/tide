#include "ui/widgets/search_field.h"

#include <QKeyEvent>
#include <QPainter>

#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {

constexpr int kDebounceMs = 200;
constexpr int kLeftMargin = 28;

}  // namespace

SearchField::SearchField(const QString& placeholder, const ThemeManager* theme, QWidget* parent)
    : QLineEdit(parent), theme_(theme) {
    setPlaceholderText(placeholder);
    setAccessibleName(placeholder);
    setClearButtonEnabled(true);
    setTextMargins(kLeftMargin, 0, 0, 0);
    setMinimumHeight(32);
    applyTheme();
    timer_.setSingleShot(true);
    timer_.setInterval(kDebounceMs);
    connect(&timer_, &QTimer::timeout, this, &SearchField::report);
    connect(this, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (text.isEmpty()) report();
        else timer_.start();
    });
    connect(this, &QLineEdit::returnPressed, this, &SearchField::report);
    if (theme_ != nullptr) {
        connect(theme_, &ThemeManager::changed, this, &SearchField::applyTheme);
    }
}

void SearchField::applyTheme() {
    const Theme& theme = themeOf(theme_);
    setStyleSheet(QStringLiteral("QLineEdit { background: %1; color: %2; border: 1px solid %3; "
                                 "border-radius: 9px; padding: 0 6px; }"
                                 "QLineEdit:focus { border: 1px solid %4; }")
                          .arg(theme.surface.name(), theme.text.name(), theme.border.name(),
                               theme.accent.name()));
    QPalette colors = palette();
    colors.setColor(QPalette::PlaceholderText, theme.muted);
    setPalette(colors);
}

void SearchField::report() {
    timer_.stop();
    const QString text = this->text().trimmed();
    if (text == reported_) return;
    reported_ = text;
    emit searchChanged(text);
}

void SearchField::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape) {
        if (text().isEmpty()) emit escaped();
        else clear();
        return;
    }
    QLineEdit::keyPressEvent(event);
}

void SearchField::paintEvent(QPaintEvent* event) {
    QLineEdit::paintEvent(event);
    QPainter painter(this);
    paintIcon(&painter, Icon::Search, QRectF(10, (height() - 16) / 2.0, 16, 16),
              themeOf(theme_).muted);
}

}  // namespace tide::ui
