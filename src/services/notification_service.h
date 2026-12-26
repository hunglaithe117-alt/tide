// Native notifications for new articles, rule notifications, and saved search alerts.
//
// Respects global toggle, quiet hours and per-feed mute (`feed.notify_new`). A feed alerts at most
// once in 15 minutes: what arrives inside that time rewrites its notification, without another
// alert, to count it all. Lives on the UI thread.
#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <QTime>
#include <QVector>

#include <functional>
#include <memory>

#include "services/post_ingest_sink.h"

namespace tide::platform {
class INotificationBridge;
}
namespace tide::storage {
class StorageEngine;
struct ExportArticle;
}

namespace tide::services {

class SettingsStore;

class NotificationService : public QObject, public IPostIngestSink {
    Q_OBJECT

public:
    static constexpr qint64 kPerFeedCooldownSecs = 15 * 60;

    NotificationService(storage::StorageEngine& engine, const SettingsStore& settings,
                        platform::INotificationBridge* bridge, QObject* parent = nullptr);
    ~NotificationService() override;

    void articlesCommitted(const PostIngestEvent& event) override;
    void lateRuleNotification(const QVector<qint64>& articleIds) override;

    // Asks the system for permission while notifications are switched on. Call once at start-up;
    // switching the setting on later asks by itself.
    void requestAuthorizationIfEnabled();

    // For tests: inject current UTC epoch seconds and current local clock time.
    void setClock(std::function<qint64()> nowEpoch, std::function<QTime()> localTime);

    static bool isInQuietHours(const QTime& now, const QString& startHHMM, const QString& endHHMM);

signals:
    void deepLinkActivated(const QString& url);

private:
    bool notificationsAllowed() const;
    void processArticles(qint64 feedId, const QVector<qint64>& regularIds,
                         const QVector<qint64>& ruleIds, bool checkSavedSearches);
    void announce(qint64 feedId, const QVector<storage::ExportArticle>& fresh, qint64 now);

    storage::StorageEngine& engine_;
    const SettingsStore& settings_;
    platform::INotificationBridge* const bridge_;
    std::function<qint64()> nowEpoch_;
    std::function<QTime()> localTime_;
    // The notification a feed last alerted with, and everything it now counts.
    struct Burst {
        qint64 openedAt = 0;
        QVector<qint64> ids;
    };
    QHash<qint64, Burst> bursts_;  // By feed.
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace tide::services
