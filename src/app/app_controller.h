// Application composition root: owns storage, network, all services, macOS platform bridges,
// retention timer, theme manager, and MainWindow in strict shutdown order.
#pragma once

#include <QJsonObject>
#include <QNetworkInformation>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>
#include <memory>

#include "platform/interfaces/speech_bridge.h"
#include "services/navigation_router.h"
#include "ui/app_context.h"

namespace tide::core {
class DiscoveryLinkExtractor;
}
namespace tide::net {
class HttpFetcher;
}
namespace tide::platform {
class IDockBadgeBridge;
class IKeychainBridge;
class ILoginItemBridge;
class INotificationBridge;
class IPowerAndActivityBridge;
}  // namespace tide::platform
namespace tide::storage {
class BackupService;
class MaintenanceService;
class StorageEngine;
}  // namespace tide::storage
namespace tide::services {
class AiRules;
class AiService;
class ArticleActions;
class BriefingService;
class ContentExtractor;
class DashboardService;
class FaviconService;
class FeedFinder;
class FetchScheduler;
class IIconDecoder;
class ImageCache;
class IngestPipeline;
class Library;
class NotificationService;
class OpmlService;
class OutboxWorker;
class PublishService;
class RetentionService;
class SettingsStore;
class SourceRegistry;
class SyncService;
class TtsController;
}  // namespace tide::services

namespace tide::ui {
class MainWindow;
class OpmlIoController;
class ThemeManager;
}  // namespace tide::ui

namespace tide::app {

// Catches what Finder and Launch Services send instead of a command line: opened .opml files and
// tide:// URLs. Install it on the application object before the event loop runs; what arrives
// before a handler is set is kept and handed over then.
class OpenRequestFilter : public QObject {
    Q_OBJECT

public:
    using Handler = std::function<void(const QString& argument)>;

    explicit OpenRequestFilter(QObject* parent = nullptr) : QObject(parent) {}

    void setHandler(Handler handler);
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    Handler handler_;
    QStringList waiting_;
};

class AppController : public QObject, public services::NavigationRouter {
    Q_OBJECT

public:
    explicit AppController(const QString& dataDir, QObject* parent = nullptr);
    ~AppController() override;

    // Replaces the macOS Keychain, notification and speech bridges, so that tests touch none of
    // them. Call before start(); a null pointer keeps the real one.
    void useBridges(std::unique_ptr<platform::IKeychainBridge> keychain,
                    std::unique_ptr<platform::INotificationBridge> notifications,
                    std::unique_ptr<platform::ISpeechBridge> speech = nullptr);

    bool start(QString* error);
    void stop();
    void handleLaunchArgument(const QString& argument);
    void handleNativeRpc(const QJsonObject& request,
                         std::function<void(const QJsonObject&)> respond);
    void navigate(const services::NavigationRequest& request) override;

    // Puts the window and the scheduler offline while the Mac has no network at all.
    void applyReachability(QNetworkInformation::Reachability reachability);

    // The nightly pass (index check, vacuum, optimize, then a backup), when a day has passed since
    // the last one that ended with a good backup. Called by a timer while the app runs.
    void runMaintenanceIfDue();

    ui::MainWindow* mainWindow() const { return window_.get(); }
    storage::StorageEngine* storageEngine() const { return engine_.get(); }
    services::SettingsStore* settingsStore() const { return settings_.get(); }
    services::IngestPipeline* ingestPipeline() const { return ingest_.get(); }
    services::FetchScheduler* fetchScheduler() const { return scheduler_.get(); }

private:
    void watchNetwork();
    void runRetention();
    void showWindow();

    QString dataDir_;

    // Declared in construction order; reverse destruction tears down UI -> services -> net -> DB.
    std::unique_ptr<storage::StorageEngine> engine_;
    std::unique_ptr<storage::BackupService> backup_;
    std::unique_ptr<storage::MaintenanceService> maintenance_;
    std::unique_ptr<services::SettingsStore> settings_;

    std::unique_ptr<platform::IKeychainBridge> keychain_;
    std::unique_ptr<platform::IPowerAndActivityBridge> power_;
    std::unique_ptr<platform::INotificationBridge> notificationBridge_;
    std::unique_ptr<platform::IDockBadgeBridge> dockBadge_;
    std::unique_ptr<platform::ILoginItemBridge> loginItem_;
    std::unique_ptr<platform::ISpeechBridge> speech_;

    std::unique_ptr<core::DiscoveryLinkExtractor> linkExtractor_;
    std::unique_ptr<services::IIconDecoder> iconDecoder_;

    std::unique_ptr<net::HttpFetcher> fetcher_;
    std::unique_ptr<net::HttpFetcher> aiFetcher_;

    std::unique_ptr<services::SourceRegistry> sources_;
    std::unique_ptr<services::FaviconService> favicons_;
    std::unique_ptr<services::OutboxWorker> outbox_;
    std::unique_ptr<services::IngestPipeline> ingest_;
    std::unique_ptr<services::FetchScheduler> scheduler_;
    std::unique_ptr<services::FeedFinder> feedFinder_;
    std::unique_ptr<services::ImageCache> imageCache_;
    std::unique_ptr<services::ContentExtractor> extractor_;
    std::unique_ptr<services::NotificationService> notifications_;
    std::unique_ptr<services::PublishService> publish_;
    std::unique_ptr<services::AiService> ai_;
    std::unique_ptr<services::AiRules> aiRules_;
    std::unique_ptr<services::SyncService> sync_;
    std::unique_ptr<services::BriefingService> briefing_;
    std::unique_ptr<services::DashboardService> dashboard_;
    std::unique_ptr<services::TtsController> tts_;
    std::unique_ptr<services::ArticleActions> articleActions_;
    std::unique_ptr<services::Library> library_;
    std::unique_ptr<services::OpmlService> opml_;
    std::unique_ptr<services::RetentionService> retention_;

    std::unique_ptr<ui::ThemeManager> theme_;
    std::unique_ptr<ui::MainWindow> window_;
    std::unique_ptr<ui::OpmlIoController> opmlIo_;  // For files opened from outside the window.
    ui::AppContext context_;
    QTimer retentionTimer_;
    QTimer maintenanceTimer_;
    bool maintaining_ = false;
    bool stopped_ = false;
};

}  // namespace tide::app
