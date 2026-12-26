#include <catch2/catch_test_macros.hpp>

#include <QHostAddress>
#include <QUrl>

#include "net/url_guard.h"

using tide::FetchKind;
using tide::net::UrlGuard;
using tide::net::UrlPolicy;
using tide::net::UrlVerdict;

namespace {
UrlVerdict check(const char* url, UrlPolicy policy = {}) {
    return UrlGuard::check(QUrl(QString::fromLatin1(url)), policy);
}
}  // namespace

TEST_CASE("non-http schemes are refused", "[url_guard]") {
    for (const char* url : {"file:///etc/passwd", "data:text/html,x", "gopher://example.com/",
                            "ftp://example.com/feed", "javascript:alert(1)", "http://", ""}) {
        INFO(url);
        CHECK(check(url) == UrlVerdict::BlockedScheme);
    }
}

TEST_CASE("loopback, metadata and reserved addresses are refused", "[url_guard]") {
    for (const char* url :
         {"http://localhost/", "http://LOCALHOST./", "http://api.localhost/", "http://127.0.0.1/",
          "http://127.9.9.9/", "http://2130706433/", "http://0x7f.1/", "http://[::1]/",
          "http://169.254.169.254/", "http://[fe80::1]/", "http://0.0.0.0/", "http://[::]/",
          "http://224.0.0.1/", "http://255.255.255.255/", "http://[ff02::1]/"}) {
        INFO(url);
        CHECK(check(url) == UrlVerdict::BlockedAddress);
        // LAN access is a separate permission and must not open these.
        CHECK(check(url, UrlPolicy{false, true}) == UrlVerdict::BlockedAddress);
    }
}

TEST_CASE("LAN addresses follow the user's setting", "[url_guard]") {
    for (const char* url : {"http://10.1.2.3/", "http://172.16.0.1/", "http://192.168.1.1/",
                            "http://[fc00::1]/", "http://100.64.0.1/"}) {
        INFO(url);
        CHECK(check(url) == UrlVerdict::BlockedPrivate);
        CHECK(check(url, UrlPolicy{false, true}) == UrlVerdict::Allowed);
    }
}

TEST_CASE("IPv6 forms that embed an IPv4 address are unwrapped", "[url_guard]") {
    CHECK(check("http://[::ffff:127.0.0.1]/") == UrlVerdict::BlockedAddress);
    CHECK(check("http://[::ffff:169.254.169.254]/") == UrlVerdict::BlockedAddress);
    CHECK(check("http://[64:ff9b::7f00:1]/") == UrlVerdict::BlockedAddress);
    CHECK(check("http://[2002:7f00:1::]/") == UrlVerdict::BlockedAddress);
    CHECK(check("http://[::ffff:10.0.0.1]/") == UrlVerdict::BlockedPrivate);
    CHECK(check("http://[::ffff:93.184.216.34]/") == UrlVerdict::Allowed);
}

TEST_CASE("public addresses and names are allowed", "[url_guard]") {
    for (const char* url : {"https://example.com/feed", "http://93.184.216.34/",
                            "http://172.32.0.1/", "https://[2606:4700::1111]/"}) {
        INFO(url);
        CHECK(check(url) == UrlVerdict::Allowed);
    }
}

TEST_CASE("request kinds decide localhost and downgrade permissions", "[url_guard]") {
    CHECK(UrlGuard::mayAllowLocalhost(FetchKind::Ai));
    CHECK(UrlGuard::mayAllowLocalhost(FetchKind::Outbox));
    CHECK_FALSE(UrlGuard::mayAllowLocalhost(FetchKind::Feed));
    CHECK_FALSE(UrlGuard::mayAllowLocalhost(FetchKind::Image));
    CHECK(UrlGuard::mayDowngrade(FetchKind::Feed));
    CHECK_FALSE(UrlGuard::mayDowngrade(FetchKind::Outbox));
    CHECK_FALSE(UrlGuard::mayDowngrade(FetchKind::Sync));
}
