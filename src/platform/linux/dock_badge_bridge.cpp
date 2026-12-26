#include "platform/linux/linux_bridges.h"

#include <memory>

namespace tide::platform::linux_impl {
namespace {

// Intentionally a no-op so tide_platform_linux stays free of Qt6::Gui / Qt6::Widgets.
class LinuxDockBadgeBridge final : public IDockBadgeBridge {
public:
    void setUnreadCount(int /*count*/) override {}
};

}  // namespace

std::unique_ptr<IDockBadgeBridge> makeDockBadgeBridge() {
    return std::make_unique<LinuxDockBadgeBridge>();
}

}  // namespace tide::platform::linux_impl
