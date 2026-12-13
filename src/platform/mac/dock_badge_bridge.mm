// 06 §5 — stub. T5.6a wraps NSApplication.sharedApplication.dockTile.
#include "platform/mac/mac_bridges.h"

#include <memory>

namespace tide::platform::mac {
namespace {

class UnavailableDockBadgeBridge final : public IDockBadgeBridge {
public:
    void setUnreadCount(int) override {}
};

}  // namespace

std::unique_ptr<IDockBadgeBridge> makeDockBadgeBridge() {
    return std::make_unique<UnavailableDockBadgeBridge>();
}

}  // namespace tide::platform::mac
