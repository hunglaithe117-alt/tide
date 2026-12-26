#import <Foundation/Foundation.h>
#import <ServiceManagement/ServiceManagement.h>

#include "platform/mac/mac_bridges_internal.h"

#include <spdlog/spdlog.h>

#include <memory>

namespace tide::platform::mac {
namespace {

void setError(QString* error, const QString& message) {
    if (error != nullptr) *error = message;
}

QString describe(NSError* error) {
    if (error == nil) return QStringLiteral("unknown error");
    return QStringLiteral("%1 (%2)")
        .arg(QString::fromNSString(error.localizedDescription))
        .arg(static_cast<qint64>(error.code));
}

class MacLoginItemBridge final : public ILoginItemBridge {
public:
    explicit MacLoginItemBridge(SMAppService* service) : service_(service) {}

    LoginItemStatus status() const override {
        if (service_ == nil) return LoginItemStatus::Unavailable;
        switch (service_.status) {
            case SMAppServiceStatusEnabled:
                return LoginItemStatus::Enabled;
            case SMAppServiceStatusRequiresApproval:
                return LoginItemStatus::RequiresApproval;
            // An app that was never registered is usually reported as "not found".
            case SMAppServiceStatusNotRegistered:
            case SMAppServiceStatusNotFound:
                return LoginItemStatus::Disabled;
        }
        return LoginItemStatus::Disabled;
    }

    bool isLaunchAtLoginEnabled() const override { return status() == LoginItemStatus::Enabled; }

    bool setLaunchAtLoginEnabled(bool enabled, QString* error) override {
        setError(error, {});
        const LoginItemStatus before = status();
        if (before == LoginItemStatus::Unavailable) {
            setError(error,
                     QStringLiteral("Launch at login is only available from the app bundle."));
            return false;
        }
        if (before == (enabled ? LoginItemStatus::Enabled : LoginItemStatus::Disabled)) return true;

        NSError* failure = nil;
        const bool ok = enabled ? [service_ registerAndReturnError:&failure]
                                : [service_ unregisterAndReturnError:&failure];

        // Registering can "succeed" and still wait for the user, or fail because of it. The status
        // tells which, so look at it before the error.
        if (enabled && status() == LoginItemStatus::RequiresApproval) {
            setError(error,
                     QStringLiteral("Allow Tide in System Settings > General > Login Items."));
            return false;
        }
        if (!ok) {
            const QString reason = describe(failure);
            spdlog::warn("login item: {} failed: {}", enabled ? "register" : "unregister",
                         reason.toStdString());
            setError(error, reason);
        }
        return ok;
    }

private:
    SMAppService* service_;
};

}  // namespace

std::unique_ptr<ILoginItemBridge> makeLoginItemBridgeWithService(SMAppService* service) {
    return std::make_unique<MacLoginItemBridge>(service);
}

std::unique_ptr<ILoginItemBridge> makeLoginItemBridge() {
    const bool bundled = NSBundle.mainBundle.bundleIdentifier != nil;
    return makeLoginItemBridgeWithService(bundled ? SMAppService.mainAppService : nil);
}

}  // namespace tide::platform::mac
