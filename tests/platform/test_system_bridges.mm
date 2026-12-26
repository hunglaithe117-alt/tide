// Dock badge, login item and keychain.
#import <AppKit/AppKit.h>
#import <Security/Security.h>
#import <ServiceManagement/ServiceManagement.h>

#include <catch2/catch_test_macros.hpp>

#include "mac_test_support.h"
#include "platform/mac/mac_bridges_internal.h"

using tide::platform::LoginItemStatus;
using namespace tide::platform::mac;

// Stands in for SMAppService so that no test can change the user's login items.
@interface FakeLoginService : NSObject
@property(nonatomic) SMAppServiceStatus status;
@property(nonatomic) SMAppServiceStatus statusAfterRegister;
@property(nonatomic) BOOL fails;
@property(nonatomic) int calls;
@end

@implementation FakeLoginService
- (BOOL)finish:(NSError**)error {
    self.calls++;
    if (self.fails && error != nil) *error = [NSError errorWithDomain:@"test" code:77 userInfo:nil];
    return !self.fails;
}
- (BOOL)registerAndReturnError:(NSError**)error {
    self.status = self.statusAfterRegister;
    return [self finish:error];
}
- (BOOL)unregisterAndReturnError:(NSError**)error {
    if (!self.fails) self.status = SMAppServiceStatusNotRegistered;
    return [self finish:error];
}
@end

namespace {

SMAppService* asService(FakeLoginService* fake) {
    return (SMAppService*)(id)fake;
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

// While alive, the keychain returns an error where it would otherwise show a dialog.
class NoKeychainPrompts {
public:
    NoKeychainPrompts() {
        SecKeychainGetUserInteractionAllowed(&previous_);
        disabled_ = SecKeychainSetUserInteractionAllowed(false) == errSecSuccess;
    }
    ~NoKeychainPrompts() { SecKeychainSetUserInteractionAllowed(previous_); }

    NoKeychainPrompts(const NoKeychainPrompts&) = delete;
    NoKeychainPrompts& operator=(const NoKeychainPrompts&) = delete;

    bool active() const { return disabled_; }

private:
    Boolean previous_ = true;
    bool disabled_ = false;
};

bool defaultKeychainIsUnlocked() {
    SecKeychainRef keychain = nullptr;
    if (SecKeychainCopyDefault(&keychain) != errSecSuccess) return false;
    SecKeychainStatus status = 0;
    const OSStatus result = SecKeychainGetStatus(keychain, &status);
    CFRelease(keychain);
    return result == errSecSuccess && (status & kSecUnlockStateStatus) != 0;
}

#pragma clang diagnostic pop

// Removes the throwaway items even when an assertion fails.
class ScratchKeychain {
public:
    ScratchKeychain()
        : bridge_(makeKeychainBridgeForService(QStringLiteral("app.tide.reader.test.") +
                                               QString::fromNSString(NSUUID.UUID.UUIDString))) {}
    ~ScratchKeychain() { bridge_->deleteSecret(key, nullptr); }

    ScratchKeychain(const ScratchKeychain&) = delete;
    ScratchKeychain& operator=(const ScratchKeychain&) = delete;

    tide::platform::IKeychainBridge* operator->() const { return bridge_.get(); }

    const QString key = QStringLiteral("throwaway");

private:
    std::unique_ptr<tide::platform::IKeychainBridge> bridge_;
};

}  // namespace

TEST_CASE("dock badge label", "[dock_badge]") {
    REQUIRE(dockBadgeLabel(-5).isEmpty());
    REQUIRE(dockBadgeLabel(0).isEmpty());
    REQUIRE(dockBadgeLabel(1) == QStringLiteral("1"));
    REQUIRE(dockBadgeLabel(9999) == QStringLiteral("9999"));
    REQUIRE(dockBadgeLabel(10000) == QStringLiteral("9999+"));
    REQUIRE(dockBadgeLabel(2147483647) == QStringLiteral("9999+"));
}

TEST_CASE("dock badge reaches the tile and clears", "[dock_badge]") {
    const auto bridge = makeDockBadgeBridge();
    bridge->setUnreadCount(3);  // Without an application there is nothing to badge.
    REQUIRE(NSApp == nil);

    // This process has no Dock icon, so the badge is set but never visible.
    NSDockTile* tile = NSApplication.sharedApplication.dockTile;
    bridge->setUnreadCount(12000);
    REQUIRE([tile.badgeLabel isEqualToString:@"9999+"]);
    bridge->setUnreadCount(0);
    REQUIRE(tile.badgeLabel.length == 0);
}

TEST_CASE("login item is unavailable outside a bundle", "[login_item]") {
    const auto bridge = makeLoginItemBridge();
    QString error;
    REQUIRE(bridge->status() == LoginItemStatus::Unavailable);
    REQUIRE_FALSE(bridge->isLaunchAtLoginEnabled());
    REQUIRE_FALSE(bridge->setLaunchAtLoginEnabled(true, &error));
    REQUIRE_FALSE(error.isEmpty());
    REQUIRE_FALSE(bridge->setLaunchAtLoginEnabled(false, nullptr));
}

TEST_CASE("login item registers, unregisters and skips needless calls", "[login_item]") {
    FakeLoginService* service = [[FakeLoginService alloc] init];
    service.status = SMAppServiceStatusNotFound;  // What an app that never registered reports.
    service.statusAfterRegister = SMAppServiceStatusEnabled;
    const auto bridge = makeLoginItemBridgeWithService(asService(service));
    QString error = QStringLiteral("stale");

    REQUIRE(bridge->setLaunchAtLoginEnabled(false, &error));
    REQUIRE(service.calls == 0);
    REQUIRE(error.isEmpty());
    REQUIRE(bridge->setLaunchAtLoginEnabled(true, &error));
    REQUIRE(bridge->isLaunchAtLoginEnabled());
    REQUIRE(bridge->setLaunchAtLoginEnabled(true, &error));
    REQUIRE(service.calls == 1);
    REQUIRE(bridge->setLaunchAtLoginEnabled(false, &error));
    REQUIRE(bridge->status() == LoginItemStatus::Disabled);
}

TEST_CASE("login item waiting for approval is not reported as enabled", "[login_item]") {
    FakeLoginService* service = [[FakeLoginService alloc] init];
    service.statusAfterRegister = SMAppServiceStatusRequiresApproval;
    const auto bridge = makeLoginItemBridgeWithService(asService(service));
    for (const BOOL fails : {NO, YES}) {
        service.fails = fails;
        QString error;
        REQUIRE_FALSE(bridge->setLaunchAtLoginEnabled(true, &error));
        REQUIRE(error.contains(QStringLiteral("System Settings")));
        REQUIRE(bridge->status() == LoginItemStatus::RequiresApproval);
        REQUIRE_FALSE(bridge->isLaunchAtLoginEnabled());
    }

    // A pending item can still be withdrawn; a failure to do so is reported.
    QString error;
    REQUIRE_FALSE(bridge->setLaunchAtLoginEnabled(false, &error));
    REQUIRE(error.contains(QStringLiteral("77")));
    service.fails = NO;
    REQUIRE(bridge->setLaunchAtLoginEnabled(false, &error));
}

TEST_CASE("keychain errors never contain the secret", "[keychain]") {
    // Both inputs are rejected before the keychain is contacted.
    const CapturedDefaultLogger captured;
    const auto bridge = makeKeychainBridgeForService(QStringLiteral("app.tide.reader.test"));
    const QString secret = QStringLiteral("hunter2-secret");
    QString error;
    REQUIRE_FALSE(bridge->setSecret({}, secret, &error));
    REQUIRE_FALSE(error.isEmpty());
    REQUIRE_FALSE(error.contains(QStringLiteral("hunter2")));

    error.clear();
    REQUIRE_FALSE(bridge->setSecret(QStringLiteral("k"), secret + QChar(0xD83D), &error));
    REQUIRE_FALSE(error.isEmpty());
    REQUIRE_FALSE(error.contains(QStringLiteral("hunter2")));
    REQUIRE_FALSE(captured.text().contains(QStringLiteral("hunter2")));

    REQUIRE_FALSE(bridge->getSecret({}, &error).has_value());
    REQUIRE_FALSE(bridge->deleteSecret({}, nullptr));
}

TEST_CASE("keychain round trip under a throwaway service", "[keychain]") {
    const NoKeychainPrompts noPrompts;
    if (!noPrompts.active()) SKIP("keychain prompts cannot be disabled");
    if (!defaultKeychainIsUnlocked()) SKIP("the default keychain is locked or missing");

    const ScratchKeychain keychain;
    QString error;
    if (!keychain->setSecret(keychain.key, QStringLiteral("first"), &error)) {
        if (error.contains(QString::number(errSecInteractionNotAllowed)) ||
            error.contains(QString::number(errSecAuthFailed))) {
            SKIP("the keychain would prompt");
        }
        FAIL(error.toStdString());
    }
    REQUIRE(error.isEmpty());
    REQUIRE(keychain->getSecret(keychain.key, &error) == QStringLiteral("first"));

    // Replaced in place, with characters outside ASCII and an embedded NUL.
    const QString second = QString::fromUtf8("m\xE1\xBA\xADt kh\xE1\xBA\xA9u \xF0\x9F\x94\x91") +
                           QChar(0) + QStringLiteral("end");
    REQUIRE(keychain->setSecret(keychain.key, second, &error));
    REQUIRE(keychain->getSecret(keychain.key, &error) == second);

    REQUIRE(keychain->setSecret(keychain.key, QString(), &error));
    REQUIRE(keychain->getSecret(keychain.key, &error) == QString());

    // A missing key is an answer, not a failure.
    REQUIRE(keychain->deleteSecret(keychain.key, &error));
    error = QStringLiteral("stale");
    REQUIRE_FALSE(keychain->getSecret(keychain.key, &error).has_value());
    REQUIRE(error.isEmpty());
    REQUIRE(keychain->deleteSecret(keychain.key, &error));
}
