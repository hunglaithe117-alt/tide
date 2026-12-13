// The unbundled binary must link tide_platform_mac without touching UNUserNotificationCenter
// (06 §1.2). It also pins the stub contract other phases code against: "unavailable", never
// a crash and never a false success.
#include <catch2/catch_test_macros.hpp>

#include <QString>

#include <memory>
#include <sstream>
#include <string>

#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/spdlog.h>

#include "platform/interfaces/keychain_bridge.h"
#include "platform/interfaces/notification_bridge.h"
#include "platform/interfaces/power_bridge.h"
#include "platform/mac/mac_bridges.h"

namespace {

// Records what a stub writes through spdlog's default logger, which is where the bridge logs.
class CapturedDefaultLogger {
public:
    CapturedDefaultLogger()
        : previous_(spdlog::default_logger()),
          logger_(std::make_shared<spdlog::logger>(
              "capture", std::make_shared<spdlog::sinks::ostream_sink_mt>(stream_, true))) {
        logger_->set_pattern("%v");
        logger_->set_level(spdlog::level::trace);
        spdlog::set_default_logger(logger_);
    }

    ~CapturedDefaultLogger() { spdlog::set_default_logger(previous_); }

    CapturedDefaultLogger(const CapturedDefaultLogger&) = delete;
    CapturedDefaultLogger& operator=(const CapturedDefaultLogger&) = delete;

    QString text() const { return QString::fromStdString(stream_.str()); }

private:
    std::shared_ptr<spdlog::logger> previous_;
    std::shared_ptr<spdlog::logger> logger_;
    std::ostringstream stream_;
};

}  // namespace

TEST_CASE("mac stubs report unavailable without a bundle") {
    const auto power = tide::platform::mac::makePowerAndActivityBridge();
    REQUIRE_FALSE(power->isSystemSleeping());
    REQUIRE_FALSE(power->isScreenLocked());
    REQUIRE(power->userIdleSeconds() == 0);

    const auto keychain = tide::platform::mac::makeKeychainBridge();
    QString error;
    REQUIRE_FALSE(keychain->getSecret(QStringLiteral("ai.api_key"), &error).has_value());
    REQUIRE_FALSE(error.isEmpty());
}

TEST_CASE("notification bridge stub delivers without a bundle") {
    // 06 §1.2 — an unbundled binary has no valid bundle identifier, so the stub must return a
    // live object and never reach UNUserNotificationCenter (which would abort here). The only
    // evidence it was entered is its one-time warning.
    CapturedDefaultLogger captured;

    const std::unique_ptr<tide::platform::INotificationBridge> bridge =
        tide::platform::mac::makeNotificationBridge();
    REQUIRE(bridge != nullptr);

    tide::platform::PlatformNotification notification;
    notification.identifier = QStringLiteral("feed-42-1");
    notification.title = QStringLiteral("The Verge");
    notification.body = QStringLiteral("3 new articles");
    notification.deepLinkUrl = QStringLiteral("tide://feed/42");

    CHECK_NOTHROW(bridge->deliver(notification));
    CHECK_NOTHROW(bridge->deliver(notification));

    const QString text = captured.text();
    INFO(text.toStdString());
    CHECK(text.count(QStringLiteral("notification bridge is a stub")) == 1);
}
