#include "net/rate_limiter.h"

#include <chrono>
#include <utility>

namespace tide::net {
namespace {

// Idle hosts are dropped once their politeness gap is long over, so the table stays small.
constexpr qint64 kForgetAfterMs = 60'000;

qint64 steadyMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

}  // namespace

RateLimiter::Lease::Lease(Lease&& other) noexcept
    : limiter_(std::exchange(other.limiter_, nullptr)),
      lane_(other.lane_),
      host_(std::move(other.host_)) {}

RateLimiter::Lease& RateLimiter::Lease::operator=(Lease&& other) noexcept {
    if (this != &other) {
        release();
        limiter_ = std::exchange(other.limiter_, nullptr);
        lane_ = other.lane_;
        host_ = std::move(other.host_);
    }
    return *this;
}

void RateLimiter::Lease::release() {
    if (RateLimiter* limiter = std::exchange(limiter_, nullptr)) limiter->release(lane_, host_);
}

RateLimiter::RateLimiter(std::function<qint64()> clock)
    : clock_(clock ? std::move(clock) : steadyMs),
      interactive_{kInteractiveLimits, 0, {}},
      background_{kBackgroundLimits, 0, {}} {}

RateLimiter::Lane& RateLimiter::laneFor(FetchLane lane) {
    return lane == FetchLane::Interactive ? interactive_ : background_;
}

const RateLimiter::Lane& RateLimiter::laneFor(FetchLane lane) const {
    return lane == FetchLane::Interactive ? interactive_ : background_;
}

RateLimiter::Attempt RateLimiter::tryAcquire(FetchLane laneId, const QString& host) {
    Lane& lane = laneFor(laneId);
    const qint64 now = clock_();
    if (lane.active >= lane.limits.maxGlobal || lane.hosts.active(host) >= lane.limits.maxPerHost) {
        return Attempt{Lease(), 0};
    }
    const qint64 last = lane.hosts.lastStartMs(host);
    if (lane.limits.hostGapMs > 0 && last >= 0 && now - last < lane.limits.hostGapMs) {
        return Attempt{Lease(), lane.limits.hostGapMs - (now - last)};
    }
    lane.hosts.forgetIdle(now - kForgetAfterMs);
    ++lane.active;
    lane.hosts.acquire(host, now);
    return Attempt{Lease(this, laneId, host), std::nullopt};
}

void RateLimiter::release(FetchLane laneId, const QString& host) {
    Lane& lane = laneFor(laneId);
    --lane.active;
    lane.hosts.release(host);
}

int RateLimiter::activeCount(FetchLane lane) const {
    return laneFor(lane).active;
}

QStringList RateLimiter::activeHosts(FetchLane lane) const {
    return laneFor(lane).hosts.activeHosts();
}

}  // namespace tide::net
