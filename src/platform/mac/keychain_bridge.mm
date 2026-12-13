// 06 §3 — stub. T5.6a wraps SecItem* for service "app.tide.reader".
#include "platform/mac/mac_bridges.h"

#include <memory>

namespace tide::platform::mac {
namespace {

constexpr const char* kUnavailable = "keychain bridge is a stub (T5.6a)";

class UnavailableKeychainBridge final : public IKeychainBridge {
public:
    bool setSecret(const QString&, const QString&, QString* error) override {
        setError(error);
        return false;
    }

    std::optional<QString> getSecret(const QString&, QString* error) const override {
        setError(error);
        return std::nullopt;
    }

    bool deleteSecret(const QString&, QString* error) override {
        setError(error);
        return false;
    }

private:
    static void setError(QString* error) {
        if (error != nullptr) {
            *error = QString::fromLatin1(kUnavailable);
        }
    }
};

}  // namespace

std::unique_ptr<IKeychainBridge> makeKeychainBridge() {
    return std::make_unique<UnavailableKeychainBridge>();
}

}  // namespace tide::platform::mac
