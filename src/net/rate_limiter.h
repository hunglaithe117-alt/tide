// Advisory slot accounting for the two fetch lanes.
//
// tryAcquire() never blocks: it returns a lease, or the time after which trying again may help.
// The limiter is confined to one thread, and every lease must be dropped on that thread before the
// limiter is destroyed.
#pragma once

#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <optional>

#include "net/fetch_types.h"
#include "net/per_host_tracker.h"

namespace tide::net {

struct LaneLimits {
    int maxGlobal = 0;
    int maxPerHost = 0;
    qint64 hostGapMs = 0;  // Minimum time between two request starts on one host.
};

inline constexpr LaneLimits kInteractiveLimits{6, 2, 0};
inline constexpr LaneLimits kBackgroundLimits{6, 1, 1000};

class RateLimiter {
public:
    // A held slot. Move-only; releasing twice is harmless.
    class Lease {
    public:
        Lease() = default;
        ~Lease() { release(); }
        Lease(Lease&& other) noexcept;
        Lease& operator=(Lease&& other) noexcept;
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;

        bool isHeld() const noexcept { return limiter_ != nullptr; }
        void release();

    private:
        friend class RateLimiter;
        Lease(RateLimiter* limiter, FetchLane lane, QString host)
            : limiter_(limiter), lane_(lane), host_(std::move(host)) {}

        RateLimiter* limiter_ = nullptr;
        FetchLane lane_ = FetchLane::Background;
        QString host_;
    };

    struct Attempt {
        Lease lease;
        // Set only when refused. 0 means "when any slot frees"; otherwise the host gap remaining.
        std::optional<qint64> retryAfterMs;
    };

    // `clock` returns monotonic milliseconds. Tests inject their own.
    explicit RateLimiter(std::function<qint64()> clock = {});

    Attempt tryAcquire(FetchLane lane, const QString& host);

    int activeCount(FetchLane lane) const;
    QStringList activeHosts(FetchLane lane) const;

private:
    struct Lane {
        LaneLimits limits;
        int active = 0;
        PerHostTracker hosts;
    };

    Lane& laneFor(FetchLane lane);
    const Lane& laneFor(FetchLane lane) const;
    void release(FetchLane lane, const QString& host);

    std::function<qint64()> clock_;
    Lane interactive_;
    Lane background_;
};

}  // namespace tide::net
