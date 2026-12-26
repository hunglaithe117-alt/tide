#include "net/url_guard.h"

#include <array>

namespace tide::net {
namespace {

struct Range {
    const char* cidr;
    UrlVerdict verdict;
};

constexpr std::array kIpv4Ranges{
    Range{"10.0.0.0/8", UrlVerdict::BlockedPrivate},        // RFC 1918
    Range{"172.16.0.0/12", UrlVerdict::BlockedPrivate},     // RFC 1918
    Range{"192.168.0.0/16", UrlVerdict::BlockedPrivate},    // RFC 1918
    Range{"100.64.0.0/10", UrlVerdict::BlockedPrivate},     // RFC 6598, carrier-grade NAT
    Range{"0.0.0.0/8", UrlVerdict::BlockedAddress},         // RFC 1122, "this host"
    Range{"169.254.0.0/16", UrlVerdict::BlockedAddress},    // RFC 3927, also cloud metadata
    Range{"192.0.0.0/24", UrlVerdict::BlockedAddress},      // RFC 6890
    Range{"198.18.0.0/15", UrlVerdict::BlockedAddress},     // RFC 2544, benchmarking
    Range{"224.0.0.0/4", UrlVerdict::BlockedAddress},       // RFC 5771, multicast
    Range{"240.0.0.0/4", UrlVerdict::BlockedAddress},       // RFC 1112, reserved + broadcast
};

constexpr std::array kIpv6Ranges{
    Range{"fc00::/7", UrlVerdict::BlockedPrivate},   // RFC 4193, unique local
    Range{"fec0::/10", UrlVerdict::BlockedPrivate},  // RFC 3879, deprecated site-local
    Range{"fe80::/10", UrlVerdict::BlockedAddress},  // RFC 4291, link-local
    Range{"ff00::/8", UrlVerdict::BlockedAddress},   // RFC 4291, multicast
};

template <std::size_t N>
UrlVerdict matchRanges(const QHostAddress& address, const std::array<Range, N>& ranges,
                       const UrlPolicy& policy) {
    for (const Range& range : ranges) {
        if (!address.isInSubnet(QHostAddress::parseSubnet(QString::fromLatin1(range.cidr)))) {
            continue;
        }
        if (range.verdict == UrlVerdict::BlockedPrivate && policy.allowPrivate) {
            return UrlVerdict::Allowed;
        }
        return range.verdict;
    }
    return UrlVerdict::Allowed;
}

// Several IPv6 forms carry an IPv4 destination. Without unwrapping them, ::ffff:127.0.0.1 or
// 64:ff9b::7f00:1 would reach an address the IPv4 table blocks.
bool embeddedIpv4(const QHostAddress& address, QHostAddress* out) {
    bool mapped = false;
    const quint32 v4 = address.toIPv4Address(&mapped);
    if (mapped) {
        *out = QHostAddress(v4);
        return true;
    }
    const Q_IPV6ADDR bytes = address.toIPv6Address();
    const auto at = [&bytes](int offset) {
        return (quint32{bytes[offset]} << 24) | (quint32{bytes[offset + 1]} << 16) |
               (quint32{bytes[offset + 2]} << 8) | quint32{bytes[offset + 3]};
    };
    if (address.isInSubnet(QHostAddress::parseSubnet(QStringLiteral("64:ff9b::/96")))) {
        *out = QHostAddress(at(12));  // RFC 6052, NAT64
        return true;
    }
    if (address.isInSubnet(QHostAddress::parseSubnet(QStringLiteral("2002::/16")))) {
        *out = QHostAddress(at(2));  // RFC 3056, 6to4
        return true;
    }
    return false;
}

}  // namespace

UrlVerdict UrlGuard::checkAddress(const QHostAddress& address, const UrlPolicy& policy) {
    if (address.isNull()) {
        return UrlVerdict::BlockedAddress;
    }
    if (address.protocol() == QAbstractSocket::IPv6Protocol) {
        QHostAddress inner;
        if (address != QHostAddress(QHostAddress::LocalHostIPv6) &&
            address != QHostAddress(QHostAddress::AnyIPv6) && embeddedIpv4(address, &inner)) {
            return checkAddress(inner, policy);
        }
    }
    // isLoopback() covers 127.0.0.0/8 and ::1.
    if (address.isLoopback()) {
        return policy.allowLoopback ? UrlVerdict::Allowed : UrlVerdict::BlockedAddress;
    }
    if (address == QHostAddress(QHostAddress::AnyIPv6)) {
        return UrlVerdict::BlockedAddress;
    }
    return address.protocol() == QAbstractSocket::IPv4Protocol
                   ? matchRanges(address, kIpv4Ranges, policy)
                   : matchRanges(address, kIpv6Ranges, policy);
}

UrlVerdict UrlGuard::check(const QUrl& url, const UrlPolicy& policy) {
    const QString scheme = url.scheme().toLower();
    if ((scheme != QLatin1String("http") && scheme != QLatin1String("https")) || !url.isValid() ||
        url.host().isEmpty()) {
        return UrlVerdict::BlockedScheme;
    }
    // QUrl has already rewritten the numeric spellings of an IPv4 address (2130706433, 0x7f.1) to
    // dotted form, so one literal check covers them.
    QHostAddress literal;
    if (literal.setAddress(url.host())) {
        return checkAddress(literal, policy);
    }
    QString host = url.host().toLower();
    while (host.endsWith(QLatin1Char('.'))) host.chop(1);
    // RFC 6761: localhost names must resolve to loopback, whatever the resolver says.
    if (host == QLatin1String("localhost") || host.endsWith(QLatin1String(".localhost"))) {
        return policy.allowLoopback ? UrlVerdict::Allowed : UrlVerdict::BlockedAddress;
    }
    return UrlVerdict::Allowed;
}

bool UrlGuard::mayAllowLocalhost(FetchKind kind) {
    switch (kind) {
        case FetchKind::Ai:
        case FetchKind::Outbox:
            return true;
        case FetchKind::Feed:
        case FetchKind::Discovery:
        case FetchKind::Image:
        case FetchKind::Favicon:
        case FetchKind::Extraction:
        case FetchKind::Sync:
            return false;
    }
    return false;
}

bool UrlGuard::mayDowngrade(FetchKind kind) {
    switch (kind) {
        case FetchKind::Outbox:
        case FetchKind::Ai:
        case FetchKind::Sync:
            return false;
        case FetchKind::Feed:
        case FetchKind::Discovery:
        case FetchKind::Image:
        case FetchKind::Favicon:
        case FetchKind::Extraction:
            return true;
    }
    return false;
}

}  // namespace tide::net
