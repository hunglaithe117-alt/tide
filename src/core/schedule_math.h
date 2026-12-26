// Fetch pacing arithmetic. Pure integer math with no clock: the caller passes `now` and stores
// the result.
#pragma once

#include <QtGlobal>

#include <optional>

namespace tide::core {

// Returns the epoch second at which feed number `index` (zero-based, in import order) of a bulk
// import becomes due.
//
// Feeds 0..batch-1 are due at `now`, the next `batch` at `now + gapSec`, and so on, so a large
// import never dispatches more than one batch at a time.
qint64 staggerNextFetch(int index, qint64 now, int batch = 20, int gapSec = 15);

// Minutes between polls: the user's choice for the feed, else the global default, but never more
// often than the publisher's <ttl> asks for. Clamped to 1..1440.
int effectiveIntervalMinutes(std::optional<int> feedMinutes, int defaultMinutes,
                             std::optional<int> ttlMinutes);

// The next due time after a success. `random01` is in [0, 1); it spreads feeds +-5 % so they do not
// all fall due together.
qint64 nextFetchAfterSuccess(qint64 now, int intervalMinutes, double random01);

// The next due time after failure number `errorCount` (1-based): 5 min, 10 min, 30 min, 2 h, then
// 6 h, +-20 %.
qint64 nextFetchAfterFailure(qint64 now, int errorCount, double random01);

// Limits a server's Retry-After to 60 s .. 24 h.
qint64 clampRetryAfter(qint64 seconds);

}  // namespace tide::core
