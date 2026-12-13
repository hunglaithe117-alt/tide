// redactUrlForLog rules from 01 §6 and the T1.2 evidence block. The secrets used here are
// distinctive substrings so a leak is a failing assertion, not a review judgement.
#include <catch2/catch_test_macros.hpp>

#include <QString>
#include <QUrl>

#include "core/log_redact.h"

using tide::core::redactUrlForLog;

TEST_CASE("test_redact_url_for_log_matches_the_evidence_block", "[redact]") {
    const QString redacted =
        redactUrlForLog(QUrl(QStringLiteral("https://user:pw@host/p?token=abc&x=1")));
    REQUIRE(redacted == QStringLiteral("https://host/p?token=***&x=1"));
    REQUIRE_FALSE(redacted.contains(QStringLiteral("pw")));
    REQUIRE_FALSE(redacted.contains(QStringLiteral("abc")));
    REQUIRE_FALSE(redacted.contains(QStringLiteral("user")));
}

TEST_CASE("test_redact_url_for_log_redacts_every_secret_parameter", "[redact]") {
    const QString redacted = redactUrlForLog(QUrl(QStringLiteral(
        "https://host/p?token=t0ken&key=k3y&sig=s1g&auth=4uth&page=2")));
    REQUIRE(redacted ==
            QStringLiteral("https://host/p?token=***&key=***&sig=***&auth=***&page=2"));
    for (const QString& secret : {QStringLiteral("t0ken"), QStringLiteral("k3y"),
                                  QStringLiteral("s1g"), QStringLiteral("4uth")}) {
        REQUIRE_FALSE(redacted.contains(secret));
    }
    // A parameter that merely contains a secret-looking word keeps its value.
    REQUIRE(redactUrlForLog(QUrl(QStringLiteral("https://host/p?tokens=page2")))
            == QStringLiteral("https://host/p?tokens=page2"));
}

TEST_CASE("test_redact_url_for_log_reduces_slack_webhook_to_host", "[redact]") {
    const QString redacted = redactUrlForLog(
        QUrl(QStringLiteral("https://hooks.slack.com/services/T00000000/B00000000/S3CRETHOOK")));
    REQUIRE(redacted == QStringLiteral("https://hooks.slack.com/***"));
    REQUIRE_FALSE(redacted.contains(QStringLiteral("S3CRETHOOK")));
}

TEST_CASE("test_redact_url_for_log_reduces_discord_webhook_to_host", "[redact]") {
    const QString redacted = redactUrlForLog(
        QUrl(QStringLiteral("https://discord.com/api/webhooks/123456/D1SCORDSECRET")));
    REQUIRE(redacted == QStringLiteral("https://discord.com/***"));
    REQUIRE_FALSE(redacted.contains(QStringLiteral("D1SCORDSECRET")));
    REQUIRE_FALSE(redacted.contains(QStringLiteral("123456")));
}

TEST_CASE("test_redact_url_for_log_reduces_teams_webhook_to_host", "[redact]") {
    const QString redacted = redactUrlForLog(
        QUrl(QStringLiteral("https://acme.webhook.office.com/webhookb2/TEAMSSECRET")));
    REQUIRE(redacted == QStringLiteral("https://acme.webhook.office.com/***"));
    REQUIRE_FALSE(redacted.contains(QStringLiteral("TEAMSSECRET")));
}

TEST_CASE("test_redact_url_for_log_drops_the_fragment", "[redact]") {
    // The fragment is never sent over HTTP, and an implicit OAuth callback carries its bearer
    // token there, so nothing between "#" and the end may survive.
    const QString redacted =
        redactUrlForLog(QUrl(QStringLiteral("https://x/cb#access_token=SECRETTOKEN")));
    REQUIRE(redacted == QStringLiteral("https://x/cb"));
    REQUIRE_FALSE(redacted.contains(QStringLiteral("SECRETTOKEN")));
    REQUIRE_FALSE(redacted.contains(QStringLiteral("access_token")));
    REQUIRE_FALSE(redacted.contains(QStringLiteral("#")));

    REQUIRE(redactUrlForLog(QUrl(QStringLiteral("https://x/cb?page=2#access_token=SECRETTOKEN")))
            == QStringLiteral("https://x/cb?page=2"));
}

TEST_CASE("test_redact_url_for_log_keeps_a_valueless_parameter_bare", "[redact]") {
    // A parameter written without "=" has no value; emitting "flag=" would invent one.
    REQUIRE(redactUrlForLog(QUrl(QStringLiteral("https://host/p?flag")))
            == QStringLiteral("https://host/p?flag"));
    REQUIRE(redactUrlForLog(QUrl(QStringLiteral("https://host/p?flag=")))
            == QStringLiteral("https://host/p?flag="));
    REQUIRE(redactUrlForLog(QUrl(QStringLiteral("https://host/p?page=2&flag")))
            == QStringLiteral("https://host/p?page=2&flag"));
    // Nothing to mask when the credential name has no value, and nothing leaks either way.
    REQUIRE(redactUrlForLog(QUrl(QStringLiteral("https://host/p?token")))
            == QStringLiteral("https://host/p?token"));
}

TEST_CASE("test_redact_url_for_log_keeps_a_harmless_url_intact", "[redact]") {
    REQUIRE(redactUrlForLog(QUrl(QStringLiteral("https://example.com/feed?page=2")))
            == QStringLiteral("https://example.com/feed?page=2"));
    REQUIRE(redactUrlForLog(QUrl(QStringLiteral("http://example.com:8080/feed")))
            == QStringLiteral("http://example.com:8080/feed"));
}

TEST_CASE("test_redact_url_for_log_keeps_non_default_port_and_path", "[redact]") {
    REQUIRE(redactUrlForLog(QUrl(QStringLiteral("https://bob:pw@example.com:8443/a/b?x=1")))
            == QStringLiteral("https://example.com:8443/a/b?x=1"));
}
