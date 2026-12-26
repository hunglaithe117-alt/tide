#include "platform/linux/linux_bridges.h"

#include <memory>

namespace tide::platform::linux_impl {
namespace {

// Safe defaults so tide_platform_linux stays free of Qt6::Gui / Qt6::DBus.
class LinuxPowerBridge final : public IPowerAndActivityBridge {
public:
    bool isSystemSleeping() const override { return false; }
    bool isScreenLocked() const override { return false; }
    qint64 userIdleSeconds() const override { return 0; }
};

}  // namespace

std::unique_ptr<IPowerAndActivityBridge> makePowerAndActivityBridge() {
    return std::make_unique<LinuxPowerBridge>();
}

}  // namespace tide::platform::linux_impl
