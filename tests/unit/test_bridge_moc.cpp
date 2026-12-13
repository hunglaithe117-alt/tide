// MOC ownership for the Q_OBJECT bridge interfaces (01 §2). The meta-object code for
// IPowerAndActivityBridge lives in tide_platform_iface, so a headless binary can spy on its
// signals without linking the Objective-C++ implementation. T2.5 depends on this: the moment
// tide_services connects to didWake, every consumer must already have the symbol.
#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>

#include "platform/interfaces/power_bridge.h"

namespace {

class MockPowerAndActivityBridge final : public tide::platform::IPowerAndActivityBridge {
public:
    bool isSystemSleeping() const override { return false; }
    bool isScreenLocked() const override { return false; }
    qint64 userIdleSeconds() const override { return 0; }

    void sleepNow() { emit willSleep(); }
};

}  // namespace

TEST_CASE("test_power_bridge_will_sleep_signal_reaches_qsignalspy", "[bridge_moc]") {
    MockPowerAndActivityBridge bridge;
    QSignalSpy spy(&bridge, &tide::platform::IPowerAndActivityBridge::willSleep);

    bridge.sleepNow();

    REQUIRE(spy.count() == 1);
}
