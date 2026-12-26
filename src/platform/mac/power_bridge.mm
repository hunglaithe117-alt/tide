#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>

#include "platform/mac/callback_gate.h"
#include "platform/mac/mac_bridges_internal.h"

#include <cmath>
#include <functional>
#include <memory>

// Selector-based because only that form of NSDistributedNotificationCenter registration accepts a
// suspension behavior.
@interface TidePowerObserver : NSObject {
@public
    std::function<void(bool)> _sleepChanged;
    std::function<void(bool)> _lockChanged;
}
@end

@implementation TidePowerObserver
- (void)willSleep:(NSNotification*)notification {
    _sleepChanged(true);
}
- (void)didWake:(NSNotification*)notification {
    _sleepChanged(false);
}
- (void)screenLocked:(NSNotification*)notification {
    _lockChanged(true);
}
- (void)screenUnlocked:(NSNotification*)notification {
    _lockChanged(false);
}
@end

namespace tide::platform::mac {
namespace {

// The notifications only report changes; the app may be launched while the screen is locked.
bool sessionIsLocked() {
    NSDictionary* session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
    id locked = session[@"CGSSessionScreenIsLocked"];
    return [locked isKindOfClass:NSNumber.class] && [locked boolValue];
}

class MacPowerBridge final : public IPowerAndActivityBridge {
public:
    MacPowerBridge(const QString& lockedName, const QString& unlockedName)
        : gate_(std::make_shared<CallbackGate>(this)),
          observer_([[TidePowerObserver alloc] init]),
          locked_(sessionIsLocked()) {
        // Run at once when already on this thread: a queued willSleep would arrive after waking.
        const std::shared_ptr<CallbackGate> gate = gate_;
        observer_->_sleepChanged = [this, gate](bool sleeping) {
            gate->run([this, sleeping] { setSleeping(sleeping); });
        };
        observer_->_lockChanged = [this, gate](bool locked) {
            gate->run([this, locked] { setLocked(locked); });
        };

        NSNotificationCenter* workspace = NSWorkspace.sharedWorkspace.notificationCenter;
        [workspace addObserver:observer_
                      selector:@selector(willSleep:)
                          name:NSWorkspaceWillSleepNotification
                        object:nil];
        [workspace addObserver:observer_
                      selector:@selector(didWake:)
                          name:NSWorkspaceDidWakeNotification
                        object:nil];

        // AppKit suspends distributed notifications while the app is in the background, which is
        // where a feed reader usually is when the screen locks.
        NSDistributedNotificationCenter* distributed =
            NSDistributedNotificationCenter.defaultCenter;
        [distributed addObserver:observer_
                        selector:@selector(screenLocked:)
                            name:lockedName.toNSString()
                          object:nil
              suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
        [distributed addObserver:observer_
                        selector:@selector(screenUnlocked:)
                            name:unlockedName.toNSString()
                          object:nil
              suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
    }

    ~MacPowerBridge() override {
        gate_->close();
        [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:observer_];
        [NSDistributedNotificationCenter.defaultCenter removeObserver:observer_];
    }

    bool isSystemSleeping() const override { return sleeping_; }
    bool isScreenLocked() const override { return locked_; }

    qint64 userIdleSeconds() const override {
        const CFTimeInterval seconds = CGEventSourceSecondsSinceLastEventType(
            kCGEventSourceStateCombinedSessionState, kCGAnyInputEventType);
        return std::isfinite(seconds) && seconds > 0 ? static_cast<qint64>(seconds) : 0;
    }

private:
    // Each emits last: a slot may destroy the bridge.
    void setSleeping(bool sleeping) {
        sleeping_ = sleeping;
        if (sleeping) {
            emit willSleep();
        } else {
            emit didWake();
        }
    }

    void setLocked(bool locked) {
        if (locked_ == locked) return;
        locked_ = locked;
        emit screenLockChanged(locked);
    }

    std::shared_ptr<CallbackGate> gate_;
    TidePowerObserver* observer_;
    bool sleeping_ = false;
    bool locked_;
};

}  // namespace

std::unique_ptr<IPowerAndActivityBridge> makePowerBridgeWithLockNames(const QString& locked,
                                                                      const QString& unlocked) {
    return std::make_unique<MacPowerBridge>(locked, unlocked);
}

std::unique_ptr<IPowerAndActivityBridge> makePowerAndActivityBridge() {
    return makePowerBridgeWithLockNames(QStringLiteral("com.apple.screenIsLocked"),
                                        QStringLiteral("com.apple.screenIsUnlocked"));
}

}  // namespace tide::platform::mac
