#include "ui/theme.h"

#include <QGuiApplication>
#include <QPalette>
#include <QStyleHints>
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
#include <QAccessibilityHints>
#endif

#include <algorithm>
#include <cmath>

#include "services/settings_store.h"

namespace tide::ui {
namespace {

std::optional<bool> gReducedMotionOverride;
std::optional<bool> gHighContrastOverride;

double linearize(double channel) {
    return channel <= 0.03928 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
}

double relativeLuminance(const QColor& c) {
    return 0.2126 * linearize(c.redF()) + 0.7152 * linearize(c.greenF())
           + 0.0722 * linearize(c.blueF());
}

}  // namespace

double Theme::contrastRatio(const QColor& a, const QColor& b) {
    const double la = relativeLuminance(a);
    const double lb = relativeLuminance(b);
    const double hi = std::max(la, lb);
    const double lo = std::min(la, lb);
    return (hi + 0.05) / (lo + 0.05);
}

Theme Theme::light() {
    Theme theme;
    theme.name = QStringLiteral("light");
    theme.rail = QColor(0xf1, 0xf2, 0xf4);
    theme.surface = QColor(0xff, 0xff, 0xff);
    theme.raised = QColor(0xe6, 0xe8, 0xec);
    theme.selection = QColor(0xd9, 0xdc, 0xe3);
    theme.border = QColor(0xda, 0xdd, 0xe2);
    theme.text = QColor(0x1f, 0x23, 0x2b);
    theme.muted = QColor(0x55, 0x5c, 0x68);
    theme.dimmed = QColor(0x58, 0x5f, 0x6b);  // >= 4.6:1 even on a selected row (WCAG AA)
    theme.accent = QColor(0x0f, 0x62, 0x6e);
    theme.onAccent = QColor(0xff, 0xff, 0xff);
    theme.fresh = QColor(0x22, 0x6b, 0x31);
    theme.star = QColor(0xb8, 0x78, 0x00);
    theme.danger = QColor(0xb3, 0x26, 0x1e);
    return theme;
}

Theme Theme::dark() {
    Theme theme;
    theme.name = QStringLiteral("dark");
    theme.isDark = true;
    theme.rail = QColor(0x1b, 0x1e, 0x23);
    theme.surface = QColor(0x14, 0x16, 0x1a);
    theme.raised = QColor(0x27, 0x2b, 0x32);
    theme.selection = QColor(0x33, 0x39, 0x43);
    theme.border = QColor(0x2f, 0x34, 0x3d);
    theme.text = QColor(0xe6, 0xe8, 0xec);
    theme.muted = QColor(0xa0, 0xa7, 0xb3);
    theme.dimmed = QColor(0x9e, 0xa5, 0xb1);
    theme.accent = QColor(0x5f, 0xc3, 0xd1);
    theme.onAccent = QColor(0x0b, 0x1b, 0x1e);
    theme.fresh = QColor(0x7a, 0xcb, 0x8a);
    theme.star = QColor(0xf0, 0xb4, 0x3c);
    theme.danger = QColor(0xf2, 0x8b, 0x82);
    return theme;
}

Theme Theme::sepia() {
    Theme theme;
    theme.name = QStringLiteral("sepia");
    theme.rail = QColor(0xef, 0xe6, 0xd3);
    theme.surface = QColor(0xf9, 0xf2, 0xe3);
    theme.raised = QColor(0xe5, 0xda, 0xc3);
    theme.selection = QColor(0xdb, 0xcd, 0xb1);
    theme.border = QColor(0xd9, 0xcc, 0xb2);
    theme.text = QColor(0x3a, 0x2f, 0x20);
    theme.muted = QColor(0x61, 0x53, 0x3f);
    theme.dimmed = QColor(0x62, 0x53, 0x3e);
    theme.accent = QColor(0x8a, 0x45, 0x13);
    theme.onAccent = QColor(0xff, 0xff, 0xff);
    theme.fresh = QColor(0x38, 0x60, 0x2a);
    theme.star = QColor(0x9a, 0x62, 0x00);
    theme.danger = QColor(0x9c, 0x2a, 0x1e);
    return theme;
}

Theme Theme::highContrast(const Theme& base) {
    Theme hc = base;
    hc.isHighContrast = true;
    if (base.isDark) {
        hc.surface = QColor(0x00, 0x00, 0x00);
        hc.rail = QColor(0x0a, 0x0c, 0x0f);
        hc.border = QColor(0x8a, 0x92, 0xa0);
        hc.text = QColor(0xff, 0xff, 0xff);
        hc.muted = QColor(0xd8, 0xdc, 0xe4);
        hc.dimmed = QColor(0xc8, 0xce, 0xd8);
        hc.accent = QColor(0x7d, 0xe6, 0xf5);
        hc.onAccent = QColor(0x00, 0x00, 0x00);
        hc.danger = QColor(0xff, 0x9c, 0x94);
    } else if (base.name == QLatin1String("sepia")) {
        hc.surface = QColor(0xfd, 0xf9, 0xef);
        hc.rail = QColor(0xf4, 0xec, 0xdc);
        hc.border = QColor(0x5a, 0x4b, 0x36);
        hc.text = QColor(0x16, 0x10, 0x09);
        hc.muted = QColor(0x3b, 0x30, 0x22);
        hc.dimmed = QColor(0x42, 0x36, 0x27);
        hc.accent = QColor(0x6b, 0x30, 0x06);
        hc.onAccent = QColor(0xff, 0xff, 0xff);
        hc.danger = QColor(0x8c, 0x1a, 0x10);
    } else {
        hc.surface = QColor(0xff, 0xff, 0xff);
        hc.rail = QColor(0xf5, 0xf6, 0xf8);
        hc.border = QColor(0x58, 0x60, 0x6d);
        hc.text = QColor(0x00, 0x00, 0x00);
        hc.muted = QColor(0x2f, 0x35, 0x40);
        hc.dimmed = QColor(0x38, 0x3f, 0x4b);
        hc.accent = QColor(0x07, 0x48, 0x52);
        hc.onAccent = QColor(0xff, 0xff, 0xff);
        hc.danger = QColor(0x96, 0x16, 0x10);
    }
    return hc;
}

bool ThemeManager::reducedMotion() {
    if (gReducedMotionOverride.has_value()) return *gReducedMotionOverride;
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    if (const QStyleHints* hints = QGuiApplication::styleHints()) {
        if (const QAccessibilityHints* a11y = hints->accessibility()) {
            return a11y->motionPreference() == Qt::MotionPreference::ReducedMotion;
        }
    }
#endif
    return false;
}

bool ThemeManager::highContrastPreferred() {
    if (gHighContrastOverride.has_value()) return *gHighContrastOverride;
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    if (const QStyleHints* hints = QGuiApplication::styleHints()) {
        if (const QAccessibilityHints* a11y = hints->accessibility()) {
            return a11y->contrastPreference() == Qt::ContrastPreference::HighContrast;
        }
    }
#endif
    return false;
}

void ThemeManager::setReducedMotionOverrideForTests(std::optional<bool> overrideValue) {
    gReducedMotionOverride = overrideValue;
}

void ThemeManager::setHighContrastOverrideForTests(std::optional<bool> overrideValue) {
    gHighContrastOverride = overrideValue;
}

ThemeManager::ThemeManager(services::SettingsStore& settings, QObject* parent)
    : QObject(parent), settings_(settings), lastReducedMotion_(reducedMotion()) {
    apply();
    connect(&settings_, &services::SettingsStore::settingChanged, this,
            [this](const QString& key, const QVariant&) {
                if (key == QLatin1String("reading.theme")) apply();
            });
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (const QStyleHints* hints = QGuiApplication::styleHints()) {
        connect(hints, &QStyleHints::colorSchemeChanged, this, [this] { apply(); });
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        if (const QAccessibilityHints* a11y = hints->accessibility()) {
            connect(a11y, &QAccessibilityHints::contrastPreferenceChanged, this,
                    [this] { apply(); });
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
            connect(a11y, &QAccessibilityHints::motionPreferenceChanged, this, [this] {
                refreshAccessibility();
            });
#endif
        }
#endif
    }
#endif
}

bool ThemeManager::isReducedMotion() const {
    return reducedMotion();
}

void ThemeManager::refreshAccessibility() {
    apply();
    const bool reduced = reducedMotion();
    if (reduced != lastReducedMotion_) {
        lastReducedMotion_ = reduced;
        emit reducedMotionChanged(reduced);
    }
}

void ThemeManager::apply() {
    QString wanted = settings_.value(QStringLiteral("reading.theme")).toString();
    if (wanted != QLatin1String("light") && wanted != QLatin1String("dark")
        && wanted != QLatin1String("sepia")) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        const bool dark = QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark;
#else
        const bool dark = QGuiApplication::palette().color(QPalette::Window).lightness() < 128;
#endif
        wanted = dark ? QStringLiteral("dark") : QStringLiteral("light");
    }
    const bool hc = highContrastPreferred();
    if (wanted == theme_.name && hc == theme_.isHighContrast) return;
    Theme base = wanted == QLatin1String("dark")    ? Theme::dark()
                 : wanted == QLatin1String("sepia") ? Theme::sepia()
                                                    : Theme::light();
    theme_ = hc ? Theme::highContrast(base) : std::move(base);
    emit changed();
}

}  // namespace tide::ui
