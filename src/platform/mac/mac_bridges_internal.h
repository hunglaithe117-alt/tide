// Pure helpers and injectable factories behind the bridges, exposed for tests. Application code
// uses mac_bridges.h.
#pragma once

#include "platform/mac/mac_bridges.h"

#include <QString>

#include <memory>

#ifdef __OBJC__
#import <AVFoundation/AVFoundation.h>
#import <ServiceManagement/ServiceManagement.h>
#import <UserNotifications/UserNotifications.h>
#endif

namespace tide::platform::mac {

// Empty for zero and negative counts, "9999+" above 9999.
QString dockBadgeLabel(int count);

// `deepLinkUrl` and `feedId` are what deliver() stored with the notification.
bool notificationBelongsToFeed(const QString& identifier, const QString& deepLinkUrl,
                               qint64 storedFeedId, qint64 feedId);

// Lets a test use a throwaway service instead of the user's real secrets.
std::unique_ptr<IKeychainBridge> makeKeychainBridgeForService(const QString& service);

// The lock notifications are system-wide, so a test must not post the real names.
std::unique_ptr<IPowerAndActivityBridge> makePowerBridgeWithLockNames(const QString& locked,
                                                                      const QString& unlocked);

#ifdef __OBJC__
// nil means "unavailable": the bridge logs and does nothing.
std::unique_ptr<INotificationBridge> makeNotificationBridgeWithCenter(
    UNUserNotificationCenter* center);
std::unique_ptr<ILoginItemBridge> makeLoginItemBridgeWithService(SMAppService* service);
std::unique_ptr<ISpeechBridge> makeSpeechBridgeWithSynthesizer(AVSpeechSynthesizer* synthesizer);
#endif

}  // namespace tide::platform::mac
