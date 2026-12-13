// 06 §4 — stub. T5.6a wraps SMAppService.mainAppService.
#include "platform/mac/mac_bridges.h"

#include <memory>

namespace tide::platform::mac {
namespace {

class UnavailableLoginItemBridge final : public ILoginItemBridge {
public:
    bool isLaunchAtLoginEnabled() const override { return false; }

    bool setLaunchAtLoginEnabled(bool, QString* error) override {
        if (error != nullptr) {
            *error = QStringLiteral("login item bridge is a stub (T5.6a)");
        }
        return false;
    }
};

}  // namespace

std::unique_ptr<ILoginItemBridge> makeLoginItemBridge() {
    return std::make_unique<UnavailableLoginItemBridge>();
}

}  // namespace tide::platform::mac
