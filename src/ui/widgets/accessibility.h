// Fixes what Qt tells assistive technology about checkable buttons and drop-downs, and the order
// in which the keyboard reaches controls.
#pragma once

class QWidget;

namespace tide::ui {

// Makes Tab visit the controls under `root` in the order its layouts show them rather than the
// order they happened to be created in. Call again after controls are added.
void orderFocusByLayout(QWidget* root);

// Qt answers a screen reader's press on a checkable button with toggle(), which never emits
// clicked(). This makes that press do what a click does. It also has drop-downs announced by
// their label, with the chosen entry as their value. Safe to call more than once.
void installAccessibility();

}  // namespace tide::ui
