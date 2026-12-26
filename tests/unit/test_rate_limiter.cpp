#include <catch2/catch_test_macros.hpp>

#include <vector>

#include "net/rate_limiter.h"
#include "net/retry_after.h"

using namespace tide::net;

TEST_CASE("the background lane holds six requests on six hosts", "[rate_limiter]") {
    qint64 now = 0;
    RateLimiter limiter([&now] { return now; });
    std::vector<RateLimiter::Lease> leases;
    for (int i = 0; i < 6; ++i) {
        auto attempt = limiter.tryAcquire(FetchLane::Background, QStringLiteral("h%1").arg(i));
        REQUIRE(attempt.lease.isHeld());
        leases.push_back(std::move(attempt.lease));
    }
    const auto refused = limiter.tryAcquire(FetchLane::Background, QStringLiteral("h7"));
    CHECK_FALSE(refused.lease.isHeld());
    CHECK(refused.retryAfterMs.has_value());
    // The other lane has its own slots.
    CHECK(limiter.tryAcquire(FetchLane::Interactive, QStringLiteral("h7")).lease.isHeld());

    leases.clear();
    CHECK(limiter.activeCount(FetchLane::Background) == 0);
    CHECK(limiter.activeHosts(FetchLane::Background).isEmpty());
}

TEST_CASE("one background host is used serially and at most once a second", "[rate_limiter]") {
    qint64 now = 0;
    RateLimiter limiter([&now] { return now; });
    const QString host = QStringLiteral("example.com");
    auto first = limiter.tryAcquire(FetchLane::Background, host);
    REQUIRE(first.lease.isHeld());
    now = 5000;
    CHECK_FALSE(limiter.tryAcquire(FetchLane::Background, host).lease.isHeld());
    first.lease.release();
    first.lease.release();
    auto second = limiter.tryAcquire(FetchLane::Background, host);
    REQUIRE(second.lease.isHeld());
    second.lease.release();

    now = 5400;
    const auto early = limiter.tryAcquire(FetchLane::Background, host);
    CHECK_FALSE(early.lease.isHeld());
    CHECK(early.retryAfterMs == 600);
    now = 6000;
    CHECK(limiter.tryAcquire(FetchLane::Background, host).lease.isHeld());
}

TEST_CASE("a moved lease releases its slot once", "[rate_limiter]") {
    RateLimiter limiter;
    {
        auto attempt = limiter.tryAcquire(FetchLane::Interactive, QStringLiteral("a"));
        RateLimiter::Lease moved = std::move(attempt.lease);
        CHECK_FALSE(attempt.lease.isHeld());
        CHECK(limiter.activeCount(FetchLane::Interactive) == 1);
    }
    CHECK(limiter.activeCount(FetchLane::Interactive) == 0);
}

TEST_CASE("host keys ignore case, port and Unicode spelling", "[rate_limiter]") {
    CHECK(canonicalHostKey(QUrl(QStringLiteral("https://Example.COM:8443/x")))
          == canonicalHostKey(QUrl(QStringLiteral("http://example.com/"))));
    CHECK(canonicalHostKey(QUrl(QString::fromUtf8("https://bücher.example/")))
          == QStringLiteral("xn--bcher-kva.example"));
}

TEST_CASE("Retry-After accepts seconds and dates", "[rate_limiter]") {
    constexpr qint64 kNow = 1445412480;  // Wed, 21 Oct 2015 07:28:00 GMT
    CHECK(parseRetryAfter("120", kNow) == 120);
    CHECK(parseRetryAfter(" 0 ", kNow) == 0);
    CHECK(parseRetryAfter("Wed, 21 Oct 2015 07:30:00 GMT", kNow) == 120);
    CHECK(parseRetryAfter("Wed, 21 Oct 2015 07:00:00 GMT", kNow) == 0);
    CHECK_FALSE(parseRetryAfter("", kNow).has_value());
    CHECK_FALSE(parseRetryAfter("-5", kNow).has_value());
    CHECK_FALSE(parseRetryAfter("soon", kNow).has_value());
}
