// 06 §2 — stub. T5.6a observes NSWorkspace sleep/wake and the screen-lock notifications.
#include "platform/mac/mac_bridges.h"

#include <memory>

namespace tide::platform::mac {
namespace {

// "Nothing is known to be sleeping/locked" is the safe answer: the scheduler keeps its normal
// cadence rather than pausing forever because a stub reported a permanent lock.
class UnavailablePowerBridge final : public IPowerAndActivityBridge {
public:
    bool isSystemSleeping() const override { return false; }
    bool isScreenLocked() const override { return false; }
    qint64 userIdleSeconds() const override { return 0; }
};

}  // namespace

std::unique_ptr<IPowerAndActivityBridge> makePowerAndActivityBridge() {
    return std::make_unique<UnavailablePowerBridge>();
}

}  // namespace tide::platform::mac
