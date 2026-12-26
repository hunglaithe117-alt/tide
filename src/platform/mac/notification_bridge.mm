#import <Foundation/Foundation.h>
#import <UserNotifications/UserNotifications.h>

#include "platform/mac/callback_gate.h"
#include "platform/mac/mac_bridges_internal.h"

#include <spdlog/spdlog.h>

#include <functional>
#include <memory>

static NSString* const kDeepLinkKey = @"tide.deepLinkUrl";
static NSString* const kFeedIdKey = @"tide.feedId";

@interface TideNotificationDelegate : NSObject <UNUserNotificationCenterDelegate> {
@public
    std::function<void(NSString*)> _activated;
}
@end

@implementation TideNotificationDelegate
- (void)userNotificationCenter:(UNUserNotificationCenter*)center
       willPresentNotification:(UNNotification*)notification
         withCompletionHandler:(void (^)(UNNotificationPresentationOptions))completionHandler {
    if (notification.request.content.interruptionLevel == UNNotificationInterruptionLevelPassive) {
        completionHandler(UNNotificationPresentationOptionList);
        return;
    }
    completionHandler(UNNotificationPresentationOptionBanner |
                      UNNotificationPresentationOptionList);
}

- (void)userNotificationCenter:(UNUserNotificationCenter*)center
    didReceiveNotificationResponse:(UNNotificationResponse*)response
             withCompletionHandler:(void (^)(void))completionHandler {
    // Anything else is a dismissal.
    if ([response.actionIdentifier isEqualToString:UNNotificationDefaultActionIdentifier]) {
        id link = response.notification.request.content.userInfo[kDeepLinkKey];
        if ([link isKindOfClass:NSString.class] && [link length] > 0) _activated(link);
    }
    completionHandler();
}
@end

namespace tide::platform::mac {
namespace {

void warnUnavailableOnce() {
    static bool warned = false;
    if (warned) return;
    warned = true;
    spdlog::warn("notifications are unavailable outside an app bundle; dropping them");
}

std::string describe(NSError* error) {
    return QString::fromNSString(error.localizedDescription).toStdString();
}

class MacNotificationBridge final : public INotificationBridge {
public:
    explicit MacNotificationBridge(UNUserNotificationCenter* center)
        : gate_(std::make_shared<CallbackGate>(this)), center_(center) {
        if (center_ == nil) return;
        delegate_ = [[TideNotificationDelegate alloc] init];
        const std::shared_ptr<CallbackGate> gate = gate_;
        delegate_->_activated = [this, gate](NSString* link) {
            const QString url = QString::fromNSString(link);
            gate->post([this, url] { emit notificationActivated(url); });
        };
        center_.delegate = delegate_;
    }

    ~MacNotificationBridge() override {
        gate_->close();
        if (center_.delegate == delegate_) center_.delegate = nil;
    }

    void requestAuthorization() override {
        const std::shared_ptr<CallbackGate> gate = gate_;
        if (center_ == nil) {
            warnUnavailableOnce();
            gate->post([this] { emit authorizationChanged(false); });
            return;
        }
        // Badge is needed for the Dock count: macOS hides it for apps denied that option.
        [center_
            requestAuthorizationWithOptions:UNAuthorizationOptionAlert |
                                            UNAuthorizationOptionSound | UNAuthorizationOptionBadge
                          completionHandler:^(BOOL granted, NSError* error) {
                            if (error != nil) {
                                spdlog::warn("notification authorization failed: {}",
                                             describe(error));
                            }
                            const bool allowed = granted;
                            gate->post([this, allowed] { emit authorizationChanged(allowed); });
                          }];
    }

    void deliver(const PlatformNotification& n) override {
        if (center_ == nil) {
            warnUnavailableOnce();
            return;
        }
        UNMutableNotificationContent* content = [[UNMutableNotificationContent alloc] init];
        content.title = n.title.toNSString();
        content.subtitle = n.subtitle.toNSString();
        content.body = n.body.toNSString();
        if (n.quiet) {
            content.interruptionLevel = UNNotificationInterruptionLevelPassive;
        } else {
            content.sound = UNNotificationSound.defaultSound;
        }
        content.userInfo = @{kDeepLinkKey : n.deepLinkUrl.toNSString(), kFeedIdKey : @(n.feedId)};
        if (n.feedId > 0) {
            content.threadIdentifier = [NSString stringWithFormat:@"feed-%lld", n.feedId];
        }

        // An empty identifier is rejected by the system.
        NSString* identifier =
            n.identifier.isEmpty() ? NSUUID.UUID.UUIDString : n.identifier.toNSString();
        UNNotificationRequest* request = [UNNotificationRequest requestWithIdentifier:identifier
                                                                              content:content
                                                                              trigger:nil];
        [center_ addNotificationRequest:request
                  withCompletionHandler:^(NSError* error) {
                    if (error != nil) {
                        spdlog::warn("notification was not delivered: {}", describe(error));
                    }
                  }];
    }

    void removeDeliveredForFeed(qint64 feedId) override {
        if (center_ == nil) return;
        UNUserNotificationCenter* center = center_;
        [center
            getDeliveredNotificationsWithCompletionHandler:^(NSArray<UNNotification*>* delivered) {
              NSMutableArray<NSString*>* matches = [NSMutableArray array];
              for (UNNotification* notification in delivered) {
                  UNNotificationRequest* request = notification.request;
                  id link = request.content.userInfo[kDeepLinkKey];
                  id feed = request.content.userInfo[kFeedIdKey];
                  const QString url =
                      [link isKindOfClass:NSString.class] ? QString::fromNSString(link) : QString();
                  const qint64 stored =
                      [feed isKindOfClass:NSNumber.class] ? [feed longLongValue] : 0;
                  if (notificationBelongsToFeed(QString::fromNSString(request.identifier), url,
                                                stored, feedId)) {
                      [matches addObject:request.identifier];
                  }
              }
              if (matches.count > 0) [center removeDeliveredNotificationsWithIdentifiers:matches];
            }];
    }

private:
    std::shared_ptr<CallbackGate> gate_;
    UNUserNotificationCenter* center_;
    TideNotificationDelegate* delegate_ = nil;  // The center only holds it weakly.
};

UNUserNotificationCenter* systemCenter() {
    if (NSBundle.mainBundle.bundleIdentifier == nil) return nil;
    // A bare binary with an embedded Info.plist has an identifier and still throws here.
    @try {
        return UNUserNotificationCenter.currentNotificationCenter;
    } @catch (NSException* exception) {
        spdlog::warn("notification center unavailable: {}",
                     QString::fromNSString(exception.reason).toStdString());
        return nil;
    }
}

}  // namespace

bool notificationBelongsToFeed(const QString& identifier, const QString& deepLinkUrl,
                               qint64 storedFeedId, qint64 feedId) {
    if (feedId <= 0) return false;
    if (storedFeedId > 0) return storedFeedId == feedId;
    const QString id = QString::number(feedId);
    // The trailing dash keeps feed 4 from matching "feed-42-...".
    return identifier.startsWith(QStringLiteral("feed-%1-").arg(id)) ||
           deepLinkUrl == QStringLiteral("tide://feed/%1").arg(id);
}

std::unique_ptr<INotificationBridge> makeNotificationBridgeWithCenter(
    UNUserNotificationCenter* center) {
    return std::make_unique<MacNotificationBridge>(center);
}

std::unique_ptr<INotificationBridge> makeNotificationBridge() {
    return makeNotificationBridgeWithCenter(systemCenter());
}

}  // namespace tide::platform::mac
