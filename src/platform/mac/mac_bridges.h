// Factories for the macOS bridge implementations.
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

namespace tide::platform::mac {

// Create at startup and connect notificationActivated before the event loop runs: a click that
// launched the app is delivered right after launch. Outside an app bundle every call is a no-op.
std::unique_ptr<INotificationBridge> makeNotificationBridge();

std::unique_ptr<IPowerAndActivityBridge> makePowerAndActivityBridge();

// getSecret() returns nullopt with an empty error when the key does not exist, and nullopt with an
// error when the keychain failed. Deleting a missing key succeeds.
std::unique_ptr<IKeychainBridge> makeKeychainBridge();

// Enabling returns false with an explanation while the user still has to approve the login item;
// status() then reports RequiresApproval.
std::unique_ptr<ILoginItemBridge> makeLoginItemBridge();

std::unique_ptr<IDockBadgeBridge> makeDockBadgeBridge();

// speak() takes the UI speed multiplier (1.0 = normal) as `rate` and replaces any current speech.
// progressChanged() reports the UTF-16 range being spoken within the whole text. finished() is
// emitted only when the text was spoken to its end, after stateChanged(Stopped).
std::unique_ptr<ISpeechBridge> makeSpeechBridge();

}  // namespace tide::platform::mac
