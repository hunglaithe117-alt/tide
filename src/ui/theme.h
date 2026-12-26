// Colours and the current theme. Widgets read tokens from here and never name a colour themselves.
#pragma once

#include <QColor>
#include <QObject>
#include <QString>

#include <optional>

namespace tide::services {
class SettingsStore;
}

namespace tide::ui {

struct Theme {
    QString name;  // "light", "dark" or "sepia".
    bool isDark = false;
    bool isHighContrast = false;

    QColor rail;            // Icon rail and list background.
    QColor surface;         // Reader, cards.
    QColor raised;          // Hovered row, field background.
    QColor selection;       // Selected row.
    QColor border;          // Hairlines.
    QColor text;
    QColor muted;           // Secondary text, inactive icons.
    QColor dimmed;          // Titles of read articles.
    QColor accent;          // Active tab, buttons, links.
    QColor onAccent;        // Text and icons on `accent`.
    QColor fresh;           // NEW mark and unread counts.
    QColor star;
    QColor danger;

    static Theme light();
    static Theme dark();
    static Theme sepia();
    static Theme highContrast(const Theme& base);

    // WCAG 2.1 contrast ratio between two opaque colors (1.0 .. 21.0).
    static double contrastRatio(const QColor& a, const QColor& b);
};

class ThemeManager : public QObject {
    Q_OBJECT

public:
    // Follows `reading.theme`; "system" follows the macOS appearance live.
    // Also honors macOS High Contrast and Reduced Motion preferences (Qt 6.12 QAccessibilityHints).
    explicit ThemeManager(services::SettingsStore& settings, QObject* parent = nullptr);

    const Theme& current() const { return theme_; }
    bool isHighContrast() const { return theme_.isHighContrast; }
    bool isReducedMotion() const;

    static bool reducedMotion();
    static bool highContrastPreferred();

    // Deterministic overrides for offscreen accessibility tests.
    static void setReducedMotionOverrideForTests(std::optional<bool> overrideValue);
    static void setHighContrastOverrideForTests(std::optional<bool> overrideValue);
    void refreshAccessibility();

signals:
    void changed();
    void reducedMotionChanged(bool reduced);

private:
    void apply();

    services::SettingsStore& settings_;
    Theme theme_;
    bool lastReducedMotion_ = false;
};

}  // namespace tide::ui
