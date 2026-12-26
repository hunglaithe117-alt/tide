// Decides which URLs and addresses the app may connect to.
//
// Feeds and article HTML are attacker-controlled. Without this check a feed could redirect the app
// to a local file, to a service on this machine or LAN, or to a cloud metadata endpoint.
#pragma once

#include <QHostAddress>
#include <QUrl>

#include "core/types.h"

namespace tide::net {

enum class UrlVerdict {
    Allowed,
    BlockedScheme,   // Not http(s), or no host.
    BlockedAddress,  // Loopback, link-local/metadata, unspecified, multicast, reserved.
    BlockedPrivate   // LAN ranges.
};

struct UrlPolicy {
    bool allowLoopback = false;
    bool allowPrivate = false;
};

class UrlGuard {
public:
    UrlGuard() = delete;

    // Checks the scheme and, when the host is an IP literal, its address. A host name still needs
    // checkAddress() on every address it resolves to.
    static UrlVerdict check(const QUrl& url, const UrlPolicy& policy);

    static UrlVerdict checkAddress(const QHostAddress& address, const UrlPolicy& policy);

    // True when `kind` may set FetchRequest::allowLocalhost.
    static bool mayAllowLocalhost(FetchKind kind);

    // True when `kind` may follow an https -> http redirect. Kinds that carry credentials or user
    // content may not.
    static bool mayDowngrade(FetchKind kind);
};

}  // namespace tide::net
