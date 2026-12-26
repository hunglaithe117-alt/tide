#include "core/schedule_math.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace tide::core {
namespace {

constexpr int kMaxIntervalMinutes = 1440;
constexpr double kSuccessJitter = 0.05;
constexpr double kFailureJitter = 0.20;
constexpr std::array<qint64, 5> kBackoffSeconds{5 * 60, 10 * 60, 30 * 60, 2 * 3600, 6 * 3600};

qint64 withJitter(qint64 seconds, double spread, double random01) {
    const double factor = 1.0 + spread * (2.0 * random01 - 1.0);
    return static_cast<qint64>(std::llround(static_cast<double>(seconds) * factor));
}

}  // namespace

qint64 staggerNextFetch(int index, qint64 now, int batch, int gapSec) {
    // A non-positive batch or gap cannot express a stagger; treat it as "one batch, no gap"
    // so a misconfigured caller degrades to "everything due now" instead of dividing by zero.
    const qint64 safeBatch = batch > 0 ? static_cast<qint64>(batch) : 1;
    const qint64 safeGap = gapSec > 0 ? static_cast<qint64>(gapSec) : 0;
    const qint64 safeIndex = index > 0 ? static_cast<qint64>(index) : 0;
    return now + (safeIndex / safeBatch) * safeGap;
}

int effectiveIntervalMinutes(std::optional<int> feedMinutes, int defaultMinutes,
                             std::optional<int> ttlMinutes) {
    const int wanted = std::max(feedMinutes.value_or(defaultMinutes), ttlMinutes.value_or(0));
    return std::clamp(wanted, 1, kMaxIntervalMinutes);
}

qint64 nextFetchAfterSuccess(qint64 now, int intervalMinutes, double random01) {
    return now + withJitter(qint64{intervalMinutes} * 60, kSuccessJitter, random01);
}

qint64 nextFetchAfterFailure(qint64 now, int errorCount, double random01) {
    const int step = std::clamp(errorCount, 1, static_cast<int>(kBackoffSeconds.size())) - 1;
    return now + withJitter(kBackoffSeconds[static_cast<std::size_t>(step)], kFailureJitter,
                            random01);
}

qint64 clampRetryAfter(qint64 seconds) {
    return std::clamp<qint64>(seconds, 60, 24 * 3600);
}

}  // namespace tide::core
