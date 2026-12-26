// Launch at login via SMAppService (ServiceManagement.framework, macOS 13+).
#pragma once

#include <QString>

namespace tide::platform {

enum class LoginItemStatus {
    Disabled,
    Enabled,
    RequiresApproval,  // Registered, but the user must allow it in System Settings.
    Unavailable,       // Not running from an app bundle.
};

class ILoginItemBridge {
public:
    virtual ~ILoginItemBridge() = default;

    virtual bool isLaunchAtLoginEnabled() const = 0;
    virtual LoginItemStatus status() const {
        return isLaunchAtLoginEnabled() ? LoginItemStatus::Enabled : LoginItemStatus::Disabled;
    }
    virtual bool setLaunchAtLoginEnabled(bool enabled, QString* error) = 0;
};

}  // namespace tide::platform
