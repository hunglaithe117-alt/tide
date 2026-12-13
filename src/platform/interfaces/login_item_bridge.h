// 06 §4 — launch at login via SMAppService (ServiceManagement.framework, macOS 13+).
#pragma once

#include <QString>

namespace tide::platform {

class ILoginItemBridge {
public:
    virtual ~ILoginItemBridge() = default;

    virtual bool isLaunchAtLoginEnabled() const = 0;
    virtual bool setLaunchAtLoginEnabled(bool enabled, QString* error) = 0;
};

}  // namespace tide::platform
