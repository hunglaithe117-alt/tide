// Harness check for the offscreen UI suite: Qt builds a QApplication, the widget layer links,
// and a platform bridge can be mocked without AppKit or UserNotifications (06 preamble).
#include <QtTest/QtTest>

#include <QSignalSpy>

#include "platform/interfaces/notification_bridge.h"

namespace {

class FakeNotificationBridge final : public tide::platform::INotificationBridge {
public:
    void requestAuthorization() override { grant(true); }
    void deliver(const tide::platform::PlatformNotification& notification) override {
        lastDelivered = notification;
    }
    void removeDeliveredForFeed(qint64 feedId) override { removedFeed = feedId; }

    tide::platform::PlatformNotification lastDelivered;
    qint64 removedFeed = -1;

private:
    void grant(bool granted) { emit authorizationChanged(granted); }
};

}  // namespace

class UiHarnessTest : public QObject {
    Q_OBJECT

private slots:
    void applicationIsLive() {
        QVERIFY(QCoreApplication::instance() != nullptr);
    }

    void notificationBridgeIsMockable() {
        FakeNotificationBridge bridge;
        QSignalSpy spy(&bridge, &tide::platform::INotificationBridge::authorizationChanged);

        tide::platform::PlatformNotification notification;
        notification.identifier = QStringLiteral("article-108");
        notification.deepLinkUrl = QStringLiteral("tide://article/108");
        bridge.deliver(notification);
        bridge.requestAuthorization();

        QCOMPARE(bridge.lastDelivered.identifier, QStringLiteral("article-108"));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(QStringLiteral("tide://article/108"), bridge.lastDelivered.deepLinkUrl);
    }
};

QTEST_MAIN(UiHarnessTest)
#include "ui_harness_test.moc"
