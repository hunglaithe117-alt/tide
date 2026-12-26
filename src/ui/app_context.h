// The long-lived services the UI uses. The composition root owns them and outlives every widget.
//
// A pointer is null when that service is not available; widgets hide what depends on it.
#pragma once

#include <QHash>
#include <QObject>

#include <algorithm>

namespace tide {
class IDiscoveryLinkExtractor;
namespace net {
class HttpFetcher;
}
namespace platform {
class IDockBadgeBridge;
class IKeychainBridge;
class ILoginItemBridge;
class INotificationBridge;
}  // namespace platform
namespace storage {
class BackupService;
class StorageEngine;
}  // namespace storage
namespace services {
class AiService;
class ArticleActions;
class BriefingService;
class ContentExtractor;
class DashboardService;
class FeedFinder;
class FetchScheduler;
class ImageCache;
class IngestPipeline;
class Library;
class NotificationService;
class OpmlService;
class OutboxWorker;
class PublishService;
class SettingsStore;
class SourceRegistry;
class SyncService;
class TtsController;
}  // namespace services
}  // namespace tide

namespace tide::ui {

class ThemeManager;

// What the ingest pipeline reported about the user's rules since the app started, kept so that it
// can be shown by windows that were not open when it happened.
class IngestActivity : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    void recordMatches(qint64 /*feedId*/, const QHash<qint64, int>& articlesByRule) {
        for (auto it = articlesByRule.cbegin(); it != articlesByRule.cend(); ++it) {
            matches_[it.key()] += it.value();
        }
        emit changed();
    }
    void recordSlowRule(qint64 ruleId, qint64 elapsedMs) {
        slow_[ruleId] = std::max(slow_.value(ruleId), elapsedMs);
        emit changed();
    }

    // New posts the rule has matched.
    qint64 matches(qint64 ruleId) const { return matches_.value(ruleId); }
    // The longest evaluation, in milliseconds, of each rule that was slow.
    const QHash<qint64, qint64>& slowRules() const { return slow_; }

signals:
    void changed();

private:
    QHash<qint64, qint64> matches_;
    QHash<qint64, qint64> slow_;
};

struct AppContext {
    storage::StorageEngine* engine = nullptr;
    storage::BackupService* backup = nullptr;
    services::SettingsStore* settings = nullptr;
    net::HttpFetcher* fetcher = nullptr;
    services::FetchScheduler* scheduler = nullptr;
    services::FeedFinder* feedFinder = nullptr;
    services::ArticleActions* articleActions = nullptr;
    services::Library* library = nullptr;
    services::OpmlService* opml = nullptr;
    services::ImageCache* imageCache = nullptr;
    services::ContentExtractor* extractor = nullptr;
    services::BriefingService* briefing = nullptr;
    services::DashboardService* dashboard = nullptr;
    services::TtsController* tts = nullptr;
    services::AiService* ai = nullptr;
    services::SourceRegistry* sources = nullptr;
    services::OutboxWorker* outbox = nullptr;
    services::PublishService* publish = nullptr;
    services::SyncService* sync = nullptr;
    services::NotificationService* notifications = nullptr;
    platform::ILoginItemBridge* loginItem = nullptr;
    platform::IKeychainBridge* keychain = nullptr;
    platform::IDockBadgeBridge* dockBadge = nullptr;
    platform::INotificationBridge* notificationBridge = nullptr;
    ThemeManager* theme = nullptr;
    // Set by the composition root. MainWindow listens to it and provides `activity`.
    services::IngestPipeline* ingest = nullptr;
    IngestActivity* activity = nullptr;
};

}  // namespace tide::ui
