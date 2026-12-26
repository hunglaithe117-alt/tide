#import <Foundation/Foundation.h>
#import <Security/Security.h>

#include "platform/mac/mac_bridges_internal.h"

#include <spdlog/spdlog.h>

#include <memory>

namespace tide::platform::mac {
namespace {

// Names the operation, the system's reason and the status code. Never the secret; the key is left
// out as well, since the caller knows it.
bool fail(const char* operation, OSStatus status, QString* error) {
    NSString* reason = CFBridgingRelease(SecCopyErrorMessageString(status, nullptr));
    const QString message =
        QStringLiteral("Keychain %1 failed: %2 (%3)")
            .arg(QString::fromLatin1(operation),
                 reason != nil ? QString::fromNSString(reason) : QStringLiteral("unknown error"))
            .arg(status);
    spdlog::warn("{}", message.toStdString());
    if (error != nullptr) *error = message;
    return false;
}

class MacKeychainBridge final : public IKeychainBridge {
public:
    explicit MacKeychainBridge(const QString& service) : service_(service) {}

    bool setSecret(const QString& key, const QString& secret, QString* error) override {
        if (!begin(key, "write", error)) return false;

        // toUtf8() would silently replace an unpaired surrogate and store a different secret.
        if (!secret.isValidUtf16()) return fail("write", errSecParam, error);
        NSDictionary* value = @{(__bridge id)kSecValueData : secret.toUtf8().toNSData()};

        // Updating to empty data reports success but keeps the old secret, so replace the item.
        if (secret.isEmpty() && !deleteSecret(key, error)) return false;

        OSStatus status = update(key, value);
        if (status == errSecItemNotFound) {
            NSMutableDictionary* item = query(key);
            [item addEntriesFromDictionary:value];
            item[(__bridge id)kSecAttrAccessible] = (__bridge id)kSecAttrAccessibleAfterFirstUnlock;
            status = SecItemAdd((__bridge CFDictionaryRef)item, nullptr);
            // Another thread added it in between.
            if (status == errSecDuplicateItem) status = update(key, value);
        }
        return status == errSecSuccess || fail("write", status, error);
    }

    std::optional<QString> getSecret(const QString& key, QString* error) const override {
        if (!begin(key, "read", error)) return std::nullopt;

        NSMutableDictionary* request = query(key);
        request[(__bridge id)kSecReturnData] = @YES;
        request[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;

        CFTypeRef result = nullptr;
        const OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)request, &result);
        NSData* data = CFBridgingRelease(result);
        if (status == errSecItemNotFound) return std::nullopt;
        if (status != errSecSuccess) {
            fail("read", status, error);
            return std::nullopt;
        }
        // An empty secret can come back without a data object.
        return data != nil ? QString::fromUtf8(QByteArray::fromNSData(data)) : QStringLiteral("");
    }

    bool deleteSecret(const QString& key, QString* error) override {
        if (!begin(key, "delete", error)) return false;
        const OSStatus status = SecItemDelete((__bridge CFDictionaryRef)query(key));
        return status == errSecSuccess || status == errSecItemNotFound ||
               fail("delete", status, error);
    }

private:
    static bool begin(const QString& key, const char* operation, QString* error) {
        if (error != nullptr) error->clear();
        // An empty account could match an item that is not ours to touch.
        return !key.isEmpty() || fail(operation, errSecParam, error);
    }

    NSMutableDictionary* query(const QString& key) const {
        return [@{
            (__bridge id)kSecClass : (__bridge id)kSecClassGenericPassword,
            (__bridge id)kSecAttrService : service_.toNSString(),
            (__bridge id)kSecAttrAccount : key.toNSString(),
        } mutableCopy];
    }

    OSStatus update(const QString& key, NSDictionary* value) const {
        return SecItemUpdate((__bridge CFDictionaryRef)query(key), (__bridge CFDictionaryRef)value);
    }

    QString service_;
};

}  // namespace

std::unique_ptr<IKeychainBridge> makeKeychainBridgeForService(const QString& service) {
    return std::make_unique<MacKeychainBridge>(service);
}

std::unique_ptr<IKeychainBridge> makeKeychainBridge() {
    return makeKeychainBridgeForService(QStringLiteral("app.tide.reader"));
}

}  // namespace tide::platform::mac
