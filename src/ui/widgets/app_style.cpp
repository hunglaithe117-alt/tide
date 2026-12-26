#include "ui/widgets/app_style.h"

#include <QApplication>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>

#include "ui/theme.h"
#include "ui/widgets/accessibility.h"

namespace tide::ui {
namespace {

// Tokens are written @name and replaced below. A push button marked default is the accent one.
const char* const kSheet = R"(
QToolTip { background: @text; color: @surface; border: none; padding: 4px 6px; }
QMenu { background: @surface; color: @text; border: 1px solid @border; border-radius: 8px;
        padding: 5px; }
QMenu::item { padding: 5px 22px 5px 12px; border-radius: 5px; }
QMenu::item:selected { background: @accent; color: @onAccent; }
QMenu::item:disabled { color: @muted; background: transparent; }
QMenu::separator { height: 1px; background: @border; margin: 5px 8px; }
QPushButton { background: @raised; color: @text; border: 1px solid @border; border-radius: 7px;
              padding: 6px 14px; min-height: 18px; }
QPushButton:hover, QPushButton:pressed { background: @selection; }
QPushButton:focus { border: 2px solid @accent; padding: 5px 13px; }
QPushButton[compact="true"] { padding: 6px 0px; }
QPushButton[compact="true"]:focus { padding: 5px 0px; }
QPushButton:default { background: @accent; color: @onAccent; border-color: @accent; }
QPushButton:default:focus { border-color: @text; }
QPushButton:disabled { color: @muted; background: @raised; border-color: @border; }
QLineEdit, QTextEdit, QPlainTextEdit, QSpinBox, QDoubleSpinBox, QComboBox, QTimeEdit {
    background: @surface; color: @text; border: 1px solid @border; border-radius: 7px;
    padding: 5px 8px; selection-background-color: @accent; selection-color: @onAccent; }
QLineEdit:focus, QTextEdit:focus, QPlainTextEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus,
QComboBox:focus, QTimeEdit:focus { border-color: @accent; }
QComboBox::drop-down { border: none; width: 22px; }
QComboBox QAbstractItemView { background: @surface; color: @text; border: 1px solid @border;
    selection-background-color: @accent; selection-color: @onAccent; outline: none; }
QScrollBar:vertical { background: transparent; width: 10px; margin: 0; }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 0; }
QScrollBar::handle { background: @selection; border-radius: 4px; margin: 1px; }
QScrollBar::handle:vertical { min-height: 28px; }
QScrollBar::handle:horizontal { min-width: 28px; }
QScrollBar::handle:hover { background: @muted; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
QSplitter::handle { background: @border; }
)";

QString styleSheetFor(const Theme& theme) {
    QString sheet = QString::fromLatin1(kSheet);
    // Longer names first: "@accent" must not eat part of another token.
    const QVector<QPair<QString, QColor>> tokens{
            {QStringLiteral("@selection"), theme.selection},
            {QStringLiteral("@onAccent"), theme.onAccent},
            {QStringLiteral("@surface"), theme.surface},
            {QStringLiteral("@accent"), theme.accent},
            {QStringLiteral("@raised"), theme.raised},
            {QStringLiteral("@border"), theme.border},
            {QStringLiteral("@muted"), theme.muted},
            {QStringLiteral("@text"), theme.text},
    };
    for (const auto& [token, color] : tokens) sheet.replace(token, color.name());
    return sheet;
}

}  // namespace

void applyAppStyle(const Theme& theme) {
    installAccessibility();
    QPalette palette;
    palette.setColor(QPalette::Window, theme.surface);
    palette.setColor(QPalette::WindowText, theme.text);
    palette.setColor(QPalette::Base, theme.surface);
    palette.setColor(QPalette::AlternateBase, theme.rail);
    palette.setColor(QPalette::Text, theme.text);
    palette.setColor(QPalette::Button, theme.raised);
    palette.setColor(QPalette::ButtonText, theme.text);
    palette.setColor(QPalette::Highlight, theme.accent);
    palette.setColor(QPalette::HighlightedText, theme.onAccent);
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    palette.setColor(QPalette::Accent, theme.accent);
#endif
    palette.setColor(QPalette::PlaceholderText, theme.muted);
    palette.setColor(QPalette::ToolTipBase, theme.text);
    palette.setColor(QPalette::ToolTipText, theme.surface);
    palette.setColor(QPalette::Link, theme.accent);
    palette.setColor(QPalette::Mid, theme.border);
    for (const QPalette::ColorRole role :
         {QPalette::Text, QPalette::WindowText, QPalette::ButtonText}) {
        palette.setColor(QPalette::Disabled, role, theme.muted);
    }
    // Fusion draws from the palette alone, so controls look the same in every theme; the native
    // style would keep the system's colours under the sepia one.
    if (QApplication::style()->name().compare(QLatin1String("fusion"), Qt::CaseInsensitive) != 0
        && qApp->property("tideStyled").isNull()) {
        QApplication::setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
        qApp->setProperty("tideStyled", true);
    }
    QApplication::setPalette(palette);
    qApp->setStyleSheet(styleSheetFor(theme));
}

void followAppStyle(ThemeManager& themes) {
    applyAppStyle(themes.current());
    QObject::connect(&themes, &ThemeManager::changed, qApp,
                     [&themes] { applyAppStyle(themes.current()); });
}

}  // namespace tide::ui
