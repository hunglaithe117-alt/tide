// Factories for the Linux bridge implementations.
//
// Create, use and destroy every bridge on the Qt main thread; the keychain bridge alone is
// stateless and may be used from any thread. Signals are always emitted on the main thread.
#pragma once

#include "platform/interfaces/dock_badge_bridge.h"
#include "platform/interfaces/keychain_bridge.h"
#include "platform/interfaces/login_item_bridge.h"
#include "platform/interfaces/notification_bridge.h"
#include "platform/interfaces/power_bridge.h"
#include "platform/interfaces/speech_bridge.h"

#include <memory>

namespace tide::platform::linux_impl {

// Uses notify-send (libnotify) when installed; no-op otherwise.
std::unique_ptr<INotificationBridge> makeNotificationBridge();

// Safe default implementation (no Qt6::Gui / Qt6::DBus dependency).
std::unique_ptr<IPowerAndActivityBridge> makePowerAndActivityBridge();

// Uses secret-tool (freedesktop Secret Service CLI). getSecret() returns nullopt with an empty
// error when the key does not exist, and nullopt with an error when secret-tool is missing or
// fails. Deleting a missing key succeeds.
std::unique_ptr<IKeychainBridge> makeKeychainBridge();

// Manages $XDG_CONFIG_HOME/autostart/app.tide.reader.desktop (fallback ~/.config/autostart/).
std::unique_ptr<ILoginItemBridge> makeLoginItemBridge();

// Safe no-op implementation (no Qt6::Gui / Qt6::Widgets dependency).
std::unique_ptr<IDockBadgeBridge> makeDockBadgeBridge();

// Uses spd-say (speech-dispatcher) or espeak-ng / espeak when installed; no-op otherwise.
// speak() takes the UI speed multiplier (1.0 = normal) as `rate` and replaces any current speech.
// finished() is emitted only when the text was spoken to its end, after stateChanged(Stopped).
std::unique_ptr<ISpeechBridge> makeSpeechBridge();

}  // namespace tide::platform::linux_impl
