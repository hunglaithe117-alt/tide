#import <AppKit/AppKit.h>

#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>

#include <thread>

#include "mac_test_support.h"
#include "platform/mac/mac_bridges_internal.h"

using tide::platform::IPowerAndActivityBridge;
using tide::platform::mac::makePowerAndActivityBridge;
using tide::platform::mac::makePowerBridgeWithLockNames;

namespace {

// The workspace center is private to this process, so nothing else sees these posts.
void postWorkspace(NSNotificationName name) {
    [NSWorkspace.sharedWorkspace.notificationCenter postNotificationName:name object:nil];
}

}  // namespace

TEST_CASE("idle time is finite and not negative", "[power_bridge]") {
    const auto bridge = makePowerAndActivityBridge();
    const qint64 idle = bridge->userIdleSeconds();
    REQUIRE(idle >= 0);
    REQUIRE(idle < 60LL * 60 * 24 * 365 * 10);
    REQUIRE_FALSE(bridge->isSystemSleeping());
}

TEST_CASE("sleep and wake are reported synchronously on the main thread", "[power_bridge]") {
    const auto bridge = makePowerAndActivityBridge();
    QSignalSpy sleep(bridge.get(), &IPowerAndActivityBridge::willSleep);
    QSignalSpy wake(bridge.get(), &IPowerAndActivityBridge::didWake);

    // No event processing here: a queued willSleep would arrive only after waking up.
    postWorkspace(NSWorkspaceWillSleepNotification);
    REQUIRE(sleep.count() == 1);
    REQUIRE(bridge->isSystemSleeping());
    postWorkspace(NSWorkspaceDidWakeNotification);
    REQUIRE(wake.count() == 1);
    REQUIRE_FALSE(bridge->isSystemSleeping());
}

TEST_CASE("power callbacks are marshalled and dropped after destruction", "[power_bridge]") {
    auto bridge = makePowerAndActivityBridge();
    int calls = 0;
    QObject::connect(bridge.get(), &IPowerAndActivityBridge::willSleep, [&] {
        ++calls;
        REQUIRE(NSThread.isMainThread);
    });
    const auto postFromThread = [] {
        std::thread([] { postWorkspace(NSWorkspaceWillSleepNotification); }).join();
    };

    postFromThread();
    REQUIRE(calls == 0);
    QCoreApplication::processEvents();
    REQUIRE(calls == 1);

    postFromThread();  // Pending when the bridge dies.
    bridge.reset();
    postFromThread();
    postWorkspace(NSWorkspaceWillSleepNotification);
    QCoreApplication::processEvents();
    REQUIRE(calls == 1);

    // A slot may destroy the sender in the middle of a system callback.
    bridge = makePowerAndActivityBridge();
    QObject::connect(bridge.get(), &IPowerAndActivityBridge::willSleep, [&] { bridge.reset(); });
    postWorkspace(NSWorkspaceWillSleepNotification);
    REQUIRE(bridge == nullptr);
}

TEST_CASE("lock changes arrive through the distributed center", "[power_bridge]") {
    // Unique names: posting the real ones would tell every app that the screen is locked.
    NSString* prefix = [@"app.tide.reader.test." stringByAppendingString:NSUUID.UUID.UUIDString];
    NSString* lockedName = [prefix stringByAppendingString:@".locked"];
    NSString* unlockedName = [prefix stringByAppendingString:@".unlocked"];
    const auto post = [](NSString* name) {
        [NSDistributedNotificationCenter.defaultCenter postNotificationName:name
                                                                     object:nil
                                                                   userInfo:nil
                                                         deliverImmediately:YES];
    };

    const auto bridge = makePowerBridgeWithLockNames(QString::fromNSString(lockedName),
                                                     QString::fromNSString(unlockedName));
    QSignalSpy spy(bridge.get(), &IPowerAndActivityBridge::screenLockChanged);

    // Start from a known state, whatever the real screen is doing.
    const bool initiallyLocked = bridge->isScreenLocked();
    post(initiallyLocked ? unlockedName : lockedName);
    if (!pumpUntil([&] { return spy.count() == 1; })) {
        SKIP("distributed notifications are not delivered in this session");
    }
    REQUIRE(spy[0][0].toBool() == !initiallyLocked);
    REQUIRE(bridge->isScreenLocked() == !initiallyLocked);

    post(initiallyLocked ? unlockedName : lockedName);  // A repeat is not a change.
    post(initiallyLocked ? lockedName : unlockedName);
    REQUIRE(pumpUntil([&] { return spy.count() == 2; }));
    pumpFor(0.1);
    REQUIRE(spy.count() == 2);
    REQUIRE(bridge->isScreenLocked() == initiallyLocked);
}
