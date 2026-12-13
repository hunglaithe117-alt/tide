// 06 §3 — macOS Keychain. Secrets never reach SQLite, QSettings or the log files.
#pragma once

#include <QString>

#include <optional>

namespace tide::platform {

class IKeychainBridge {
public:
    virtual ~IKeychainBridge() = default;

    virtual bool setSecret(const QString& key, const QString& secret, QString* error) = 0;
    virtual std::optional<QString> getSecret(const QString& key, QString* error) const = 0;
    virtual bool deleteSecret(const QString& key, QString* error) = 0;
};

}  // namespace tide::platform
