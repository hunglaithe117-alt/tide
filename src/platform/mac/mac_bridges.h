// Factories for the macOS bridge implementations (06 §1–§6).
//
// AppController calls these once at startup (T5.6b). Every stub below answers "unavailable";
// T5.6a fills the real bars for notifications/power/keychain/login-item/dock badge and T6.6b
// for speech. The signatures are the frozen contract, so callers are written once.
#pragma once

#include "platform/interfaces/dock_badge_bridge.h"
#include "platform/interfaces/keychain_bridge.h"
#include "platform/interfaces/login_item_bridge.h"
#include "platform/interfaces/notification_bridge.h"
#include "platform/interfaces/power_bridge.h"
#include "platform/interfaces/speech_bridge.h"

#include <memory>

namespace tide::platform::mac {

std::unique_ptr<INotificationBridge> makeNotificationBridge();
std::unique_ptr<IPowerAndActivityBridge> makePowerAndActivityBridge();
std::unique_ptr<IKeychainBridge> makeKeychainBridge();
std::unique_ptr<ILoginItemBridge> makeLoginItemBridge();
std::unique_ptr<IDockBadgeBridge> makeDockBadgeBridge();
std::unique_ptr<ISpeechBridge> makeSpeechBridge();

}  // namespace tide::platform::mac
