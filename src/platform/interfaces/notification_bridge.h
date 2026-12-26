// User notifications. Pure C++ interface so headless tests can mock it; the macOS implementation
// is in src/platform/mac/notification_bridge.mm.
#pragma once

#include <QObject>
#include <QString>

namespace tide::platform {

struct PlatformNotification {
    QString identifier;   // e.g., "feed-42-<epoch>" or "article-108"
    QString title;        // e.g., "The Verge"
    QString subtitle;     // optional
    QString body;         // e.g., "3 new articles" or article title
    QString deepLinkUrl;  // "tide://article/108" or "tide://feed/42"
    // Owning feed, 0 if unknown. removeDeliveredForFeed() needs it to find "article-108".
    qint64 feedId = 0;
    // Replaces the notification with the same identifier without alerting again.
    bool quiet = false;
};

class INotificationBridge : public QObject {
    Q_OBJECT

public:
    ~INotificationBridge() override = default;

    virtual void requestAuthorization() = 0;
    virtual void deliver(const PlatformNotification& n) = 0;
    virtual void removeDeliveredForFeed(qint64 feedId) = 0;

signals:
    void authorizationChanged(bool granted);
    void notificationActivated(QString deepLinkUrl);
};

}  // namespace tide::platform
