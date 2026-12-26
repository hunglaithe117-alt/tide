// Nothing here reaches the real notification center: this binary has no bundle identifier, and the
// behaviour behind the guard is tested against a fake center.
#import <UserNotifications/UserNotifications.h>

#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>

#include <thread>

#include "mac_test_support.h"
#include "platform/mac/mac_bridges_internal.h"

using tide::platform::INotificationBridge;
using tide::platform::PlatformNotification;
using tide::platform::mac::makeNotificationBridge;
using tide::platform::mac::makeNotificationBridgeWithCenter;
using tide::platform::mac::notificationBelongsToFeed;

@interface FakeNotification : NSObject
@property(nonatomic) UNNotificationRequest* request;
@end
@implementation FakeNotification
@end

@interface FakeResponse : NSObject
@property(nonatomic) NSString* actionIdentifier;
@property(nonatomic) FakeNotification* notification;
@end
@implementation FakeResponse
@end

@interface FakeCenter : NSObject
@property(nonatomic, weak) id<UNUserNotificationCenterDelegate> delegate;
@property(nonatomic) NSMutableArray<UNNotificationRequest*>* requests;
@property(nonatomic) NSArray<NSString*>* removed;
@property(nonatomic) UNAuthorizationOptions options;
@property(nonatomic, copy) void (^authorization)(BOOL, NSError*);
@end

@implementation FakeCenter
- (instancetype)init {
    if ((self = [super init])) _requests = [NSMutableArray array];
    return self;
}
- (void)requestAuthorizationWithOptions:(UNAuthorizationOptions)options
                      completionHandler:(void (^)(BOOL, NSError*))handler {
    self.options = options;
    self.authorization = handler;
}
- (void)addNotificationRequest:(UNNotificationRequest*)request
         withCompletionHandler:(void (^)(NSError*))handler {
    [self.requests addObject:request];
    handler([NSError errorWithDomain:@"test" code:1 userInfo:nil]);
}
- (void)getDeliveredNotificationsWithCompletionHandler:(void (^)(NSArray*))handler {
    NSMutableArray* delivered = [NSMutableArray array];
    for (UNNotificationRequest* request in self.requests) {
        FakeNotification* notification = [[FakeNotification alloc] init];
        notification.request = request;
        [delivered addObject:notification];
    }
    std::thread([&] { handler(delivered); }).join();
}
- (void)removeDeliveredNotificationsWithIdentifiers:(NSArray<NSString*>*)identifiers {
    self.removed = identifiers;
}
@end

namespace {

UNUserNotificationCenter* asCenter(FakeCenter* fake) {
    return (UNUserNotificationCenter*)(id)fake;
}

PlatformNotification sample() {
    PlatformNotification n;
    n.identifier = QStringLiteral("article-108");
    n.title = QStringLiteral("The Verge");
    n.body = QStringLiteral("Title");
    n.deepLinkUrl = QStringLiteral("tide://article/108");
    n.feedId = 42;
    return n;
}

void click(id<UNUserNotificationCenterDelegate> delegate, UNNotificationRequest* request,
           NSString* action = UNNotificationDefaultActionIdentifier) {
    FakeResponse* response = [[FakeResponse alloc] init];
    response.actionIdentifier = action;
    response.notification = [[FakeNotification alloc] init];
    response.notification.request = request;
    __block bool completed = false;
    [delegate userNotificationCenter:(UNUserNotificationCenter*)(id)NSNull.null
        didReceiveNotificationResponse:(UNNotificationResponse*)(id)response
                 withCompletionHandler:^{
                   completed = true;
                 }];
    REQUIRE(completed);
}

}  // namespace

TEST_CASE("notifications degrade to one logged no-op without a bundle", "[notification_bridge]") {
    REQUIRE(NSBundle.mainBundle.bundleIdentifier == nil);
    const CapturedDefaultLogger captured;
    const auto bridge = makeNotificationBridge();
    QSignalSpy authorization(bridge.get(), &INotificationBridge::authorizationChanged);

    CHECK_NOTHROW(bridge->deliver(sample()));
    CHECK_NOTHROW(bridge->deliver(sample()));
    CHECK_NOTHROW(bridge->removeDeliveredForFeed(42));
    CHECK_NOTHROW(bridge->requestAuthorization());
    QCoreApplication::processEvents();

    REQUIRE(authorization.count() == 1);
    REQUIRE_FALSE(authorization[0][0].toBool());
    REQUIRE(captured.text().count(QStringLiteral("outside an app bundle")) == 1);
}

TEST_CASE("a delivered notification carries its content and link", "[notification_bridge]") {
    FakeCenter* center = [[FakeCenter alloc] init];
    const auto bridge = makeNotificationBridgeWithCenter(asCenter(center));
    QSignalSpy activated(bridge.get(), &INotificationBridge::notificationActivated);

    bridge->deliver(sample());
    bridge->deliver({});  // An empty identifier would be rejected by the system.
    REQUIRE(center.requests.count == 2);
    REQUIRE([center.requests[0].identifier isEqualToString:@"article-108"]);
    REQUIRE([center.requests[0].content.title isEqualToString:@"The Verge"]);
    REQUIRE(center.requests[1].identifier.length > 0);

    click(center.delegate, center.requests[0], UNNotificationDismissActionIdentifier);
    click(center.delegate, center.requests[1]);  // No link to open.
    QCoreApplication::processEvents();
    REQUIRE(activated.isEmpty());

    click(center.delegate, center.requests[0]);
    QCoreApplication::processEvents();
    REQUIRE(activated.count() == 1);
    REQUIRE(activated[0][0].toString() == QStringLiteral("tide://article/108"));
}

TEST_CASE("a foreign payload is ignored", "[notification_bridge]") {
    FakeCenter* center = [[FakeCenter alloc] init];
    const auto bridge = makeNotificationBridgeWithCenter(asCenter(center));
    QSignalSpy activated(bridge.get(), &INotificationBridge::notificationActivated);
    UNMutableNotificationContent* content = [[UNMutableNotificationContent alloc] init];
    content.userInfo = @{@"tide.deepLinkUrl" : @7, @"tide.feedId" : @"42"};
    UNNotificationRequest* request = [UNNotificationRequest requestWithIdentifier:@"x"
                                                                          content:content
                                                                          trigger:nil];
    [center.requests addObject:request];
    click(center.delegate, request);
    bridge->removeDeliveredForFeed(42);
    QCoreApplication::processEvents();
    REQUIRE(activated.isEmpty());
    REQUIRE(center.removed == nil);
}

TEST_CASE("a new alert is a banner in front of the app and a quiet update is not",
          "[notification_bridge]") {
    FakeCenter* center = [[FakeCenter alloc] init];
    const auto bridge = makeNotificationBridgeWithCenter(asCenter(center));
    PlatformNotification update = sample();
    update.quiet = true;
    bridge->deliver(sample());
    bridge->deliver(update);
    REQUIRE(center.requests.count == 2);
    REQUIRE([center.requests[0].identifier isEqualToString:center.requests[1].identifier]);
    REQUIRE(center.requests[0].content.sound != nil);
    REQUIRE(center.requests[1].content.sound == nil);
    REQUIRE(center.requests[1].content.interruptionLevel ==
            UNNotificationInterruptionLevelPassive);

    const auto shown = [&](UNNotificationRequest* request) {
        FakeNotification* notification = [[FakeNotification alloc] init];
        notification.request = request;
        __block UNNotificationPresentationOptions options = 0;
        [center.delegate userNotificationCenter:asCenter(center)
                        willPresentNotification:(UNNotification*)(id)notification
                          withCompletionHandler:^(UNNotificationPresentationOptions chosen) {
                            options = chosen;
                          }];
        return options;
    };
    REQUIRE((shown(center.requests[0]) & UNNotificationPresentationOptionBanner) != 0);
    REQUIRE((shown(center.requests[1]) & UNNotificationPresentationOptionBanner) == 0);
}

TEST_CASE("only the feed's own notifications are removed", "[notification_bridge]") {
    REQUIRE(notificationBelongsToFeed(QStringLiteral("feed-4-99"), {}, 0, 4));
    REQUIRE_FALSE(notificationBelongsToFeed(QStringLiteral("feed-42-99"), {}, 0, 4));
    REQUIRE(notificationBelongsToFeed(QStringLiteral("x"), QStringLiteral("tide://feed/4"), 0, 4));
    REQUIRE_FALSE(
        notificationBelongsToFeed(QStringLiteral("x"), QStringLiteral("tide://feed/42"), 0, 4));
    REQUIRE(notificationBelongsToFeed(QStringLiteral("article-4"), {}, 7, 7));
    REQUIRE_FALSE(notificationBelongsToFeed(QStringLiteral("article-4"), {}, 7, 4));
    REQUIRE_FALSE(notificationBelongsToFeed(QStringLiteral("article-4"), {}, 0, 0));

    FakeCenter* center = [[FakeCenter alloc] init];
    const auto bridge = makeNotificationBridgeWithCenter(asCenter(center));
    bridge->deliver(sample());
    PlatformNotification other = sample();
    other.identifier = QStringLiteral("feed-420-1");
    other.feedId = 420;
    bridge->deliver(other);
    bridge->removeDeliveredForFeed(42);
    REQUIRE([center.removed isEqualToArray:@[ @"article-108" ]]);
}

TEST_CASE("notification callbacks are marshalled and dropped after death",
          "[notification_bridge]") {
    FakeCenter* center = [[FakeCenter alloc] init];
    auto bridge = makeNotificationBridgeWithCenter(asCenter(center));
    int answers = 0;
    int clicks = 0;
    QObject::connect(bridge.get(), &INotificationBridge::authorizationChanged, [&](bool granted) {
        ++answers;
        REQUIRE(granted);
        REQUIRE(NSThread.isMainThread);
    });
    QObject::connect(bridge.get(), &INotificationBridge::notificationActivated, [&] { ++clicks; });
    const auto answer = [&] { std::thread([&] { center.authorization(YES, nil); }).join(); };

    bridge->requestAuthorization();
    REQUIRE((center.options & UNAuthorizationOptionAlert) != 0);
    answer();
    REQUIRE(answers == 0);
    QCoreApplication::processEvents();
    REQUIRE(answers == 1);

    bridge->deliver(sample());
    id<UNUserNotificationCenterDelegate> delegate = center.delegate;
    answer();  // Pending when the bridge dies.
    bridge.reset();
    REQUIRE(center.delegate == nil);
    answer();
    click(delegate, center.requests[0]);
    QCoreApplication::processEvents();
    REQUIRE(answers == 1);
    REQUIRE(clicks == 0);
}

TEST_CASE("a dying bridge leaves its successor's delegate alone", "[notification_bridge]") {
    FakeCenter* center = [[FakeCenter alloc] init];
    auto first = makeNotificationBridgeWithCenter(asCenter(center));
    const auto second = makeNotificationBridgeWithCenter(asCenter(center));
    first.reset();
    REQUIRE(center.delegate != nil);
}
