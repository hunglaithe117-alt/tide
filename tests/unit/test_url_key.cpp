// canonicalUrlKey rules from 02 §2.1. Expected values come from the spec steps and the T1.2
// evidence block, not from the implementation.
#include <catch2/catch_test_macros.hpp>

#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QUrlQuery>

#include "core/url.h"

using tide::core::canonicalUrlKey;

TEST_CASE("test_canonical_url_key_matches_the_evidence_block", "[url_key]") {
    const QString evidenceInput =
        QStringLiteral(" HTTP://Example.COM:80/feed/?utm_source=x&b=2&a=1#frag ");
    REQUIRE(canonicalUrlKey(evidenceInput) == QStringLiteral("http://example.com/feed?a=1&b=2"));
}

TEST_CASE("test_canonical_url_key_converts_idn_host_to_punycode", "[url_key]") {
    REQUIRE(canonicalUrlKey(QString::fromUtf8("http://bücher.example/feed"))
            == QStringLiteral("http://xn--bcher-kva.example/feed"));
    REQUIRE(canonicalUrlKey(QString::fromUtf8("http://例え.jp/"))
            == QStringLiteral("http://xn--r8jz45g.jp/"));
}

TEST_CASE("test_canonical_url_key_drops_only_default_ports", "[url_key]") {
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com:80/feed"))
            == QStringLiteral("http://example.com/feed"));
    REQUIRE(canonicalUrlKey(QStringLiteral("https://example.com:443/feed"))
            == QStringLiteral("https://example.com/feed"));
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com:8080/feed"))
            == QStringLiteral("http://example.com:8080/feed"));
    // 80 is not the default port of https, so it is part of the identity there.
    REQUIRE(canonicalUrlKey(QStringLiteral("https://example.com:80/feed"))
            == QStringLiteral("https://example.com:80/feed"));
}

TEST_CASE("test_canonical_url_key_strips_trailing_slash_from_non_root_paths", "[url_key]") {
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com/feed/"))
            == QStringLiteral("http://example.com/feed"));
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com/feed///"))
            == QStringLiteral("http://example.com/feed"));
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com/"))
            == QStringLiteral("http://example.com/"));
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com"))
            == QStringLiteral("http://example.com/"));
}

TEST_CASE("test_canonical_url_key_resolves_dot_segments", "[url_key]") {
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com/a/./b/../c/"))
            == QStringLiteral("http://example.com/a/c"));
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com/../../feed"))
            == QStringLiteral("http://example.com/feed"));
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com/a/."))
            == QStringLiteral("http://example.com/a"));
}

TEST_CASE("test_canonical_url_key_drops_fragment", "[url_key]") {
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com/feed#latest"))
            == QStringLiteral("http://example.com/feed"));
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com/feed?a=1#latest"))
            == QStringLiteral("http://example.com/feed?a=1"));
}

TEST_CASE("test_canonical_url_key_is_idempotent_and_keeps_percent_encoding_stable", "[url_key]") {
    // Step 8: FullyEncoded leaves an encoded separator encoded, so "/a%2Fb" is one segment.
    const QString encoded = canonicalUrlKey(QStringLiteral("http://example.com/a%2Fb?q=a%20b"));
    REQUIRE(encoded == QStringLiteral("http://example.com/a%2Fb?q=a%20b"));
    REQUIRE(canonicalUrlKey(encoded) == encoded);

    // FullyEncoded spells "~" unescaped, and the second pass must not re-escape it.
    const QString tilde = canonicalUrlKey(QStringLiteral("http://example.com/%7Euser"));
    REQUIRE(tilde == QStringLiteral("http://example.com/~user"));
    REQUIRE(canonicalUrlKey(tilde) == tilde);
}

TEST_CASE("test_canonical_url_key_sorts_decoded_query_pairs", "[url_key]") {
    // 02 §2.1 leaves the sort sub-step ambiguous; this pins the choice recorded in url.cpp:
    // pairs are compared after percent-decoding, so "%7A" orders as "z", and one decoded
    // value always re-encodes to one spelling.
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com/p?%7A=1&a=2"))
            == QStringLiteral("http://example.com/p?a=2&z=1"));
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com/p?b=2&a=%41"))
            == QStringLiteral("http://example.com/p?a=A&b=2"));
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com/p?a=A&b=2"))
            == canonicalUrlKey(QStringLiteral("http://example.com/p?b=2&a=%41")));
    // Duplicate keys order by value, so the pair list is a canonical multiset.
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com/p?b=2&b=1"))
            == QStringLiteral("http://example.com/p?b=1&b=2"));
}

TEST_CASE("test_canonical_url_key_strips_tracking_parameters_only", "[url_key]") {
    REQUIRE(canonicalUrlKey(QStringLiteral(
                "https://example.com/feed?utm_source=a&utm_medium=b&fbclid=c&gclid=d&mc_cid=e"
                "&mc_eid=f&ref_src=g&keep=1"))
            == QStringLiteral("https://example.com/feed?keep=1"));
    // A parameter that merely starts with the same letters is not tracking.
    REQUIRE(canonicalUrlKey(QStringLiteral("http://example.com/feed?utm=1&ref=2&reference=3"))
            == QStringLiteral("http://example.com/feed?ref=2&reference=3&utm=1"));
}

TEST_CASE("test_canonical_url_key_keeps_an_ipv6_literal", "[url_key]") {
    // 02 §2.1 step 3 punycodes a DNS name; an address literal is not one, and QUrl::toAce()
    // rejects "::1", which used to empty the key for every IPv6 feed.
    REQUIRE(canonicalUrlKey(QStringLiteral("http://[::1]:8080/feed"))
            == QStringLiteral("http://[::1]:8080/feed"));
    REQUIRE(canonicalUrlKey(QStringLiteral("https://[2001:db8::1]/feed"))
            == QStringLiteral("https://[2001:db8::1]/feed"));
    // One identity whatever the case of a hex group.
    const QString uppercase = canonicalUrlKey(QStringLiteral("http://[::FFFF:1.2.3.4]/feed"));
    REQUIRE(uppercase == QStringLiteral("http://[::ffff:1.2.3.4]/feed"));
    REQUIRE(canonicalUrlKey(uppercase) == uppercase);
}

TEST_CASE("test_canonical_url_key_re_encodes_query_values_once", "[url_key]") {
    // "%26" is data inside one parameter, not a separator: the canonical key must still parse
    // as a single pair whose decoded value is "a&b".
    const QString key = canonicalUrlKey(QStringLiteral("https://e.test/p?q=a%26b"));
    const QList<QPair<QString, QString>> items =
        QUrlQuery(QUrl(key)).queryItems(QUrl::FullyDecoded);
    REQUIRE(items.size() == 1);
    REQUIRE(items.first().first == QStringLiteral("q"));
    REQUIRE(items.first().second == QStringLiteral("a&b"));

    // The encoded form and the corrupted "q=a&b" spelling are different URLs.
    REQUIRE(canonicalUrlKey(QStringLiteral("https://e.test/p?q=a%26b&z=1"))
            != canonicalUrlKey(QStringLiteral("https://e.test/p?q=a&b&z=1")));
}

TEST_CASE("test_canonical_url_key_is_idempotent_for_reserved_characters", "[url_key]") {
    const QStringList urls = {
        QStringLiteral("https://e.test/p?q=a%26b"),
        QStringLiteral("https://e.test/p?q=a%3Db"),
        QStringLiteral("https://e.test/p?q=a%23b"),
        QStringLiteral("https://e.test/p?q=100%25"),
        QStringLiteral("https://e.test/p?q=a+b"),
        QStringLiteral("https://e.test/p?q=a%20b"),
        QStringLiteral("https://e.test/p?b=2&b=1"),
        QStringLiteral("https://e.test/p?q="),
        QStringLiteral("https://e.test/p?flag"),
    };
    for (const QString& url : urls) {
        const QString key = canonicalUrlKey(url);
        REQUIRE_FALSE(key.isEmpty());
        REQUIRE(canonicalUrlKey(key) == key);
    }
}

TEST_CASE("test_canonical_url_key_drops_userinfo", "[url_key]") {
    REQUIRE(canonicalUrlKey(QStringLiteral("http://alice:s3cret@example.com/feed"))
            == QStringLiteral("http://example.com/feed"));
}

TEST_CASE("test_canonical_url_key_rejects_non_http_urls", "[url_key]") {
    REQUIRE(canonicalUrlKey(QStringLiteral("ftp://example.com/feed")).isEmpty());
    REQUIRE(canonicalUrlKey(QStringLiteral("file:///etc/passwd")).isEmpty());
    REQUIRE(canonicalUrlKey(QStringLiteral("example.com/feed")).isEmpty());
    REQUIRE(canonicalUrlKey(QStringLiteral("   ")).isEmpty());
}

TEST_CASE("test_canonical_url_key_equal_feeds_share_a_key", "[url_key]") {
    const QStringList spellings = {
        QStringLiteral("http://Example.com/feed"),
        QStringLiteral("  http://example.com/feed/  "),
        QStringLiteral("http://example.com:80/feed"),
        QStringLiteral("http://example.com/./feed"),
        QStringLiteral("http://example.com/feed?utm_campaign=x"),
    };
    for (const QString& spelling : spellings) {
        REQUIRE(canonicalUrlKey(spelling) == QStringLiteral("http://example.com/feed"));
    }
}
