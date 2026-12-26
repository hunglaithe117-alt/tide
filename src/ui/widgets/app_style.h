// Dresses the stock Qt controls (menus, buttons, fields, dialogs, scroll bars) in the theme.
#pragma once

namespace tide::ui {

struct Theme;
class ThemeManager;

// Sets the application's style, palette and style sheet.
void applyAppStyle(const Theme& theme);

// Applies the current theme now and after every change.
void followAppStyle(ThemeManager& themes);

}  // namespace tide::ui
