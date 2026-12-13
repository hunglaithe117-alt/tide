// 06 §1 — stub. T5.6a installs the UNUserNotificationCenter delegate and the nil-bundle
// identifier guard; until then notifications are dropped after one warning.
#include "platform/mac/mac_bridges.h"

#include <spdlog/spdlog.h>

#include <memory>

namespace tide::platform::mac {
namespace {

void warnUnavailable() {
    static bool warned = false;
    if (!warned) {
        warned = true;
        spdlog::warn("notification bridge is a stub; notifications are dropped (T5.6a)");
    }
}

class UnavailableNotificationBridge final : public INotificationBridge {
public:
    void requestAuthorization() override { warnUnavailable(); }
    void deliver(const PlatformNotification&) override { warnUnavailable(); }
    void removeDeliveredForFeed(qint64) override {}
};

}  // namespace

std::unique_ptr<INotificationBridge> makeNotificationBridge() {
    return std::make_unique<UnavailableNotificationBridge>();
}

}  // namespace tide::platform::mac
