#include "app/app_controller.h"

#include <QDir>
#include <QFile>
#include <QDateTime>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QUrl>

#include <utility>

#include "core/discovery_links.h"
#include "core/log.h"
#include "core/ready_future.h"
#include "net/http_fetcher.h"
#if defined(Q_OS_MACOS)
#include "platform/mac/mac_bridges.h"
#elif defined(Q_OS_LINUX)
#include "platform/linux/linux_bridges.h"
#endif
#include "services/ai_rules.h"
#include "services/ai_service.h"
#include "services/article_actions.h"
#include "services/briefing_service.h"
#include "services/content_extractor.h"
#include "services/dashboard_service.h"
#include "services/favicon_service.h"
#include "services/feed_finder.h"
#include "services/fetch_scheduler.h"
#include "services/icon_decoder.h"
#include "services/image_cache.h"
#include "services/ingest_pipeline.h"
#include "services/library.h"
#include "services/native_host.h"
#include "services/notification_service.h"
#include "services/opml_service.h"
#include "services/outbox_worker.h"
#include "services/publish_service.h"
#include "services/retention_service.h"
#include "services/settings_store.h"
#include "services/sources/source_registry.h"
#include "services/sync_service.h"
#include "services/tts_controller.h"
#include "storage/backup_service.h"
#include "storage/migration_runner.h"
#include "storage/maintenance_service.h"
#include "storage/storage_engine.h"
#include "ui/dialogs/add_feed_dialog.h"
#include "ui/dialogs/icon_decoder_qt.h"
#include "ui/dialogs/opml_io_dialog.h"
#include "ui/shell/main_window.h"
#include "ui/theme.h"
#include "ui/widgets/app_style.h"

namespace tide::app {

void OpenRequestFilter::setHandler(Handler handler) {
    handler_ = std::move(handler);
    if (!handler_) return;
    const QStringList waiting = std::exchange(waiting_, {});
    for (const QString& argument : waiting) handler_(argument);
}

bool OpenRequestFilter::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() != QEvent::FileOpen) return QObject::eventFilter(watched, event);
    const auto* open = static_cast<const QFileOpenEvent*>(event);
    // A file has a path; a tide:// link has only a URL.
    const QString argument =
        open->file().isEmpty() ? open->url().toString(QUrl::FullyEncoded) : open->file();
    if (argument.isEmpty()) return true;
    if (handler_) {
        handler_(argument);
    } else {
        waiting_.append(argument);
    }
    return true;
}

AppController::AppController(const QString& dataDir, QObject* parent)
    : QObject(parent), dataDir_(dataDir) {}

AppController::~AppController() {
    stop();
}

void AppController::useBridges(std::unique_ptr<platform::IKeychainBridge> keychain,
                               std::unique_ptr<platform::INotificationBridge> notifications,
                               std::unique_ptr<platform::ISpeechBridge> speech) {
    keychain_ = std::move(keychain);
    notificationBridge_ = std::move(notifications);
    speech_ = std::move(speech);
}

bool AppController::start(QString* error) {
    if (!QDir().mkpath(dataDir_)) {
        if (error) *error = QStringLiteral("Cannot create data directory: %1").arg(dataDir_);
        return false;
    }

    const QString dbPath = QDir(dataDir_).filePath(QStringLiteral("tide.db"));
    {
        storage::StorageError dbErr;
        auto db = storage::openMigrated(dbPath, &dbErr);
        if (!db) {
            if (error) *error = dbErr.message;
            return false;
        }
        if (auto closeErr = db->close()) {
            if (error) *error = closeErr->message;
            return false;
        }
    }

    engine_ = std::make_unique<storage::StorageEngine>(dbPath);
    if (auto err = engine_->start()) {
        if (error) *error = err->message;
        return false;
    }

    backup_ = std::make_unique<storage::BackupService>(*engine_);
    maintenance_ = std::make_unique<storage::MaintenanceService>(*engine_);
    settings_ = std::make_unique<services::SettingsStore>(*engine_);
    settings_->load();

    // Sync runtime log level from settings.
    auto syncLogLevel = [this] {
        bool ok = false;
        const auto lvl = core::Logger::parseLevel(
            settings_->value(QStringLiteral("logging.level")).toString(), &ok);
        if (ok) core::Logger::setLevel(lvl);
    };
    connect(settings_.get(), &services::SettingsStore::settingChanged, this,
            [syncLogLevel](const QString& key) {
                if (key == QLatin1String("logging.level")) syncLogLevel();
            });

    // Platform bridges (safe no-ops outside an app bundle / when optional CLI tools are absent).
#if defined(Q_OS_MACOS)
    if (!keychain_) keychain_ = platform::mac::makeKeychainBridge();
    power_ = platform::mac::makePowerAndActivityBridge();
    if (!notificationBridge_) notificationBridge_ = platform::mac::makeNotificationBridge();
    dockBadge_ = platform::mac::makeDockBadgeBridge();
    loginItem_ = platform::mac::makeLoginItemBridge();
    if (!speech_) speech_ = platform::mac::makeSpeechBridge();
#elif defined(Q_OS_LINUX)
    if (!keychain_) keychain_ = platform::linux_impl::makeKeychainBridge();
    power_ = platform::linux_impl::makePowerAndActivityBridge();
    if (!notificationBridge_) notificationBridge_ = platform::linux_impl::makeNotificationBridge();
    dockBadge_ = platform::linux_impl::makeDockBadgeBridge();
    loginItem_ = platform::linux_impl::makeLoginItemBridge();
    if (!speech_) speech_ = platform::linux_impl::makeSpeechBridge();
#endif

    linkExtractor_ = std::make_unique<core::DiscoveryLinkExtractor>();
    iconDecoder_ = std::make_unique<ui::IconDecoderQt>();

    fetcher_ = std::make_unique<net::HttpFetcher>();
    aiFetcher_ = std::make_unique<net::HttpFetcher>(services::AiService::fetcherOptions());

    const auto allowLocalNetwork = [this] {
        return settings_ != nullptr
               && settings_->value(QStringLiteral("network.allow_local_feeds")).toBool();
    };
    fetcher_->setAllowPrivateNetworks(allowLocalNetwork());
    connect(settings_.get(), &services::SettingsStore::settingChanged, this,
            [this, allowLocalNetwork](const QString& key) {
                if (key == QLatin1String("network.allow_local_feeds") && fetcher_ != nullptr) {
                    fetcher_->setAllowPrivateNetworks(allowLocalNetwork());
                }
            });

    services::SourceOptions sourceOptions;
    sourceOptions.allowLocalNetwork = allowLocalNetwork;
    sources_ = std::make_unique<services::SourceRegistry>(*fetcher_, keychain_.get(),
                                                          sourceOptions);
    favicons_ = std::make_unique<services::FaviconService>(*engine_, *fetcher_, *linkExtractor_,
                                                           *iconDecoder_);
    outbox_ = std::make_unique<services::OutboxWorker>(*engine_, *fetcher_, *settings_,
                                                       keychain_.get());
    ingest_ = std::make_unique<services::IngestPipeline>(*engine_, favicons_.get(),
                                                         outbox_->ingestEnqueuer());

    services::SchedulerOptions schedOpts;
    schedOpts.transport = sources_->transport();
    scheduler_ = std::make_unique<services::FetchScheduler>(
        *engine_, *fetcher_, *settings_, *ingest_, power_.get(), std::move(schedOpts));

    feedFinder_ = std::make_unique<services::FeedFinder>(*fetcher_, *linkExtractor_);
    imageCache_ = std::make_unique<services::ImageCache>(*fetcher_, *settings_,
                                                         services::ImageCache::defaultDirectory());
    extractor_ = std::make_unique<services::ContentExtractor>(*engine_, *fetcher_, *settings_);
    notifications_ = std::make_unique<services::NotificationService>(*engine_, *settings_,
                                                                     notificationBridge_.get());
    publish_ = std::make_unique<services::PublishService>(*engine_);
    ai_ = std::make_unique<services::AiService>(*engine_, *aiFetcher_, *settings_, *keychain_);
    sync_ = std::make_unique<services::SyncService>(*engine_, *fetcher_, *settings_,
                                                    keychain_.get());
    briefing_ = std::make_unique<services::BriefingService>(*engine_);
    dashboard_ = std::make_unique<services::DashboardService>(*engine_);
    tts_ = std::make_unique<services::TtsController>(*speech_, *settings_);
    articleActions_ = std::make_unique<services::ArticleActions>(*engine_, *settings_);
    library_ = std::make_unique<services::Library>(*engine_, scheduler_.get());
    library_->setSecretStore(sources_.get());
    opml_ = std::make_unique<services::OpmlService>(*engine_);
    retention_ = std::make_unique<services::RetentionService>(*engine_);

    // Wire post-ingest sinks (after COMMIT on UI thread).
    ingest_->addSink(extractor_.get());
    ingest_->addSink(notifications_.get());
    ingest_->addSink(publish_.get());
    // Rules with an "ai_matches" condition are decided after ingest; this does nothing while AI
    // is off.
    aiRules_ = std::make_unique<services::AiRules>(
        *engine_, *settings_, *ai_, [this](QVector<services::AiRuleHit> hits) {
            QVector<QFuture<std::optional<QVector<qint64>>>> writes;
            for (const services::AiRuleHit& hit : hits) {
                writes.append(ingest_->applyRuleOutcome({hit.articleId}, hit.outcome));
            }
            if (writes.isEmpty()) return core::makeReadyFuture(true);
            return QtFuture::whenAll(writes.begin(), writes.end())
                .then([](const QList<QFuture<std::optional<QVector<qint64>>>>& done) {
                    // False makes AiRules try this page again instead of moving past it.
                    for (const auto& write : done) {
                        if (write.isCanceled() || !write.result()) return false;
                    }
                    return true;
                });
        });
    ingest_->addSink(aiRules_.get());
    connect(ingest_.get(), &services::IngestPipeline::webhooksQueued, outbox_.get(),
            &services::OutboxWorker::drainNow);

    // Theme + style + MainWindow.
    theme_ = std::make_unique<ui::ThemeManager>(*settings_);
    ui::followAppStyle(*theme_);

    ui::AppContext& ctx = context_;
    ctx.engine = engine_.get();
    ctx.backup = backup_.get();
    ctx.settings = settings_.get();
    ctx.fetcher = fetcher_.get();
    ctx.scheduler = scheduler_.get();
    ctx.feedFinder = feedFinder_.get();
    ctx.articleActions = articleActions_.get();
    ctx.library = library_.get();
    ctx.opml = opml_.get();
    ctx.imageCache = imageCache_.get();
    ctx.extractor = extractor_.get();
    ctx.briefing = briefing_.get();
    ctx.dashboard = dashboard_.get();
    ctx.tts = tts_.get();
    ctx.ai = ai_.get();
    ctx.sources = sources_.get();
    ctx.outbox = outbox_.get();
    ctx.publish = publish_.get();
    ctx.ingest = ingest_.get();
    ctx.sync = sync_.get();
    ctx.notifications = notifications_.get();
    ctx.loginItem = loginItem_.get();
    ctx.keychain = keychain_.get();
    ctx.dockBadge = dockBadge_.get();
    ctx.notificationBridge = notificationBridge_.get();
    ctx.theme = theme_.get();

    window_ = std::make_unique<ui::MainWindow>(ctx);
    opmlIo_ = std::make_unique<ui::OpmlIoController>(*opml_, theme_.get());

    connect(notifications_.get(), &services::NotificationService::deepLinkActivated, window_.get(),
            &ui::MainWindow::openDeepLink);

    notifications_->requestAuthorizationIfEnabled();
    // Before the first tick, so that nothing is fetched while there is no network.
    watchNetwork();

    // Start background workers. Retention runs every 6 hours, and once after the first ingest
    // because many sessions are shorter than that.
    connect(
        ingest_.get(), &services::IngestPipeline::committed, this, [this] { runRetention(); },
        Qt::SingleShotConnection);
    scheduler_->start();
    outbox_->start();
    publish_->start();
    // Tagging or starring a post by hand changes what a published tag or saved search holds.
    connect(engine_->storageSignals(), &storage::StorageSignals::articlesChanged, publish_.get(),
            &services::PublishService::articlesEdited, Qt::QueuedConnection);
    sync_->start();

    retentionTimer_.setInterval(6 * 60 * 60 * 1000);
    connect(&retentionTimer_, &QTimer::timeout, this, &AppController::runRetention);
    retentionTimer_.start();

    // Looked at every hour, and first a few minutes in so that launch stays quick.
    connect(ingest_.get(), &services::IngestPipeline::committed, this,
            [this] { maintenance_->noteFetchCompleted(); });
    maintenanceTimer_.setInterval(60 * 60 * 1000);
    connect(&maintenanceTimer_, &QTimer::timeout, this, &AppController::runMaintenanceIfDue);
    maintenanceTimer_.start();
    QTimer::singleShot(5 * 60 * 1000, this, &AppController::runMaintenanceIfDue);

    return true;
}

void AppController::runMaintenanceIfDue() {
    if (stopped_ || maintaining_ || maintenance_ == nullptr || backup_ == nullptr) return;
    const QString marker = QDir(dataDir_).filePath(QStringLiteral("last-maintenance"));
    const QDateTime last = QFileInfo(marker).lastModified();
    if (last.isValid() && last.secsTo(QDateTime::currentDateTime()) < 24 * 60 * 60) return;
    maintaining_ = true;

    // Without its own backup: a backup reports back through this thread, which the service's
    // destructor blocks while it waits, so quitting during one would hang.
    storage::MaintenanceOptions options;
    options.runBackup = false;
    maintenance_->runOnce(options).then(this, [this, marker](const storage::MaintenanceReport&) {
        if (stopped_) return;
        backup_->backupNow(QString(), [this, marker](const storage::BackupResult& result) {
            maintaining_ = false;
            if (!result.ok) return;  // Tried again in an hour.
            QFile file(marker);
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                core::Logger::get("app")->warn("cannot record the maintenance run");
            }
        });
    });
}

void AppController::runRetention() {
    if (retention_ != nullptr && settings_ != nullptr) {
        retention_->run(services::RetentionService::policyFromSettings(*settings_));
    }
}

void AppController::watchNetwork() {
    if (!QNetworkInformation::loadBackendByFeatures(
            QNetworkInformation::Feature::Reachability)) {
        core::Logger::get("app")->warn("no network status backend; assuming the Mac is online");
        return;
    }
    const QNetworkInformation* network = QNetworkInformation::instance();
    connect(network, &QNetworkInformation::reachabilityChanged, this,
            &AppController::applyReachability, Qt::UniqueConnection);
    applyReachability(network->reachability());
}

void AppController::applyReachability(QNetworkInformation::Reachability reachability) {
    // Unknown, or only a local network, is no reason to stop: a feed may still answer.
    if (window_) {
        window_->setOffline(reachability == QNetworkInformation::Reachability::Disconnected);
    }
}

void AppController::showWindow() {
    window_->show();
    window_->raise();
    window_->activateWindow();
}

void AppController::handleLaunchArgument(const QString& argument) {
    if (argument.isEmpty() || !window_) return;
    if (const auto req = services::parseNavigationArgument(argument)) {
        navigate(*req);
    }
}

void AppController::handleNativeRpc(const QJsonObject& request,
                                    std::function<void(const QJsonObject&)> respond) {
    if (stopped_ || engine_ == nullptr) {
        respond(QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), QStringLiteral("Tide is shutting down")},
        });
        return;
    }
    services::NativeHostHandler handler(
        *engine_, library_.get(), QStringLiteral("app"),
        [this](const QString& target) {
            if (target.isEmpty()) {
                showWindow();
            } else {
                handleLaunchArgument(target);
            }
        },
        this);
    handler.handleRequest(request).then(this, [respond = std::move(respond)](
                                                  const QJsonObject& reply) { respond(reply); });
}

void AppController::navigate(const services::NavigationRequest& request) {
    if (!window_) return;
    switch (request.kind) {
        case services::NavigationKind::Activate:
            showWindow();
            break;
        case services::NavigationKind::Article:
            window_->openDeepLink(QStringLiteral("tide://article/%1").arg(request.articleId));
            break;
        case services::NavigationKind::Feed:
            window_->openDeepLink(QStringLiteral("tide://feed/%1").arg(request.feedId));
            break;
        case services::NavigationKind::Subscribe: {
            window_->switchTab(ui::RailTab::Discover);
            showWindow();
            // Filled in only: subscribing stays the user's decision.
            auto* form = new ui::AddFeedDialog(context_, window_.get());
            form->setAttribute(Qt::WA_DeleteOnClose);
            form->setInitialUrl(request.subscribeUrl.toString(QUrl::FullyEncoded));
            form->show();
            break;
        }
        case services::NavigationKind::Search:
            showWindow();
            window_->openDeepLink(request.source);
            break;
        case services::NavigationKind::ImportOpml:
            showWindow();
            if (opmlIo_ != nullptr && !request.opmlPath.isEmpty()) {
                opmlIo_->importFromPath(request.opmlPath, window_.get(), true);
            }
            break;
    }
}

void AppController::stop() {
    if (stopped_) return;
    stopped_ = true;

    retentionTimer_.stop();
    maintenanceTimer_.stop();
    if (scheduler_) scheduler_->stop();
    if (outbox_) outbox_->stop();
    if (publish_) publish_->stop();
    if (sync_) sync_->stop();
    if (extractor_) extractor_->stop();
    if (tts_) tts_->stop();
    if (ingest_) {
        ingest_->removeSink(extractor_.get());
        ingest_->removeSink(notifications_.get());
        ingest_->removeSink(publish_.get());
        ingest_->removeSink(aiRules_.get());
    }

    opmlIo_.reset();
    window_.reset();
    context_ = {};
    theme_.reset();
    retention_.reset();
    opml_.reset();
    library_.reset();
    articleActions_.reset();
    tts_.reset();
    dashboard_.reset();
    briefing_.reset();
    aiRules_.reset();
    sync_.reset();
    ai_.reset();
    publish_.reset();
    notifications_.reset();
    extractor_.reset();
    imageCache_.reset();
    feedFinder_.reset();
    scheduler_.reset();
    ingest_.reset();
    outbox_.reset();
    favicons_.reset();
    sources_.reset();
    aiFetcher_.reset();
    fetcher_.reset();
    settings_.reset();
    maintenance_.reset();
    backup_.reset();
    if (engine_) {
        engine_->close();
        engine_.reset();
    }
}

}  // namespace tide::app
