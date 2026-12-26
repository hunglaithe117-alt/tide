// The settings the composition root itself applies: a change takes effect while the app runs
// (T5.6c a).
#include <catch2/catch_test_macros.hpp>

#include <QHostAddress>
#include <QNetworkInterface>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include "app/app_controller.h"
#include "core/log.h"
#include "platform/interfaces/keychain_bridge.h"
#include "platform/interfaces/notification_bridge.h"
#include "platform/interfaces/speech_bridge.h"
#include "services/fetch_scheduler.h"
#include "services/settings_store.h"
#include "storage/repositories/feed_repository.h"
#include "storage/storage_engine.h"
#include "support/sanitizer.h"

namespace tide {
namespace {

class Keychain final : public platform::IKeychainBridge {
public:
    bool setSecret(const QString&, const QString&, QString*) override { return true; }
    std::optional<QString> getSecret(const QString&, QString*) const override {
        return std::nullopt;
    }
    bool deleteSecret(const QString&, QString*) override { return true; }
};

class Notifications final : public platform::INotificationBridge {
public:
    void requestAuthorization() override {}
    void deliver(const platform::PlatformNotification&) override {}
    void removeDeliveredForFeed(qint64) override {}
};

class Speech final : public platform::ISpeechBridge {
public:
    QVector<platform::SpeechVoice> availableVoices() const override { return {}; }
    void speak(const QString&, const QString&, float) override {}
    void pause() override {}
    void resume() override {}
    void stop() override {}
    platform::SpeechState state() const override { return platform::SpeechState::Stopped; }
};

struct App {
    App() {
        QStandardPaths::setTestModeEnabled(true);
        controller.useBridges(std::make_unique<Keychain>(), std::make_unique<Notifications>(),
                              std::make_unique<Speech>());
        QString error;
        const bool started = controller.start(&error);
        INFO(error.toStdString());
        REQUIRE(started);
    }

    void set(const char* key, const QVariant& value) {
        REQUIRE(controller.settingsStore()->set(QString::fromLatin1(key), value));
    }

    template <typename Fn>
    auto run(Fn&& fn) {
        auto future = controller.storageEngine()->submit(storage::StoragePriority::Interactive,
                                                         std::forward<Fn>(fn));
        future.waitForFinished();
        return future.result();
    }

    QTemporaryDir dir;
    app::AppController controller{dir.path()};
};

// A private address of this Mac itself: a request to it never leaves the machine.
QString ownPrivateAddress() {
    for (const QHostAddress& address : QNetworkInterface::allAddresses()) {
        if (address.protocol() != QAbstractSocket::IPv4Protocol) continue;
        if (address.isInSubnet(QHostAddress(QStringLiteral("10.0.0.0")), 8)
            || address.isInSubnet(QHostAddress(QStringLiteral("172.16.0.0")), 12)
            || address.isInSubnet(QHostAddress(QStringLiteral("192.168.0.0")), 16)) {
            return address.toString();
        }
    }
    return {};
}

}  // namespace

TEST_CASE("a new log level applies at once", "[app_settings]") {
    App app;
    app.set("logging.level", QStringLiteral("error"));
    CHECK(core::Logger::level() == core::LogLevel::Error);
    app.set("logging.level", QStringLiteral("debug"));
    CHECK(core::Logger::level() == core::LogLevel::Debug);
}

TEST_CASE("allowing local feeds applies to the next fetch", "[app_settings]") {
    const QString host = ownPrivateAddress();
    if (host.isEmpty()) SKIP("this machine has no private IPv4 address");
    App app;
    const qint64 id = app.run([&](storage::StorageContext& context) {
        Feed feed;
        feed.url = QStringLiteral("http://%1:9/feed").arg(host);  // Nothing listens there.
        feed.urlKey = feed.url;
        feed.title = QStringLiteral("Local");
        feed.nextFetchAt = 4'000'000'000;  // Only refresh() fetches it.
        qint64 row = 0;
        storage::FeedRepository(context.db).insert(feed, &row);
        return row;
    });
    QSignalSpy done(app.controller.fetchScheduler(), &services::FetchScheduler::feedFinished);
    const auto failure = [&] {
        const qsizetype before = done.size();
        app.controller.fetchScheduler()->refresh({id});
        REQUIRE(QTest::qWaitFor([&] { return done.size() > before; },
                                30'000 * test::kTimeScale));
        return app.run([id](storage::StorageContext& context) {
            Feed feed;
            bool found = false;
            storage::FeedRepository(context.db).get(id, &feed, &found);
            return feed.lastError;
        });
    };

    const QString refused = failure();
    app.set("network.allow_local_feeds", true);
    const QString attempted = failure();
    app.set("network.allow_local_feeds", false);
    const QString refusedAgain = failure();
    INFO(refused.toStdString());
    INFO(attempted.toStdString());
    CHECK_FALSE(refused.isEmpty());
    CHECK(attempted != refused);  // It got as far as connecting.
    CHECK(refusedAgain == refused);
}

}  // namespace tide
