// Fetch pacing arithmetic (03 §3.3).
//
// Pure integer math so the scheduler and the OPML importer agree on the same stagger without
// either owning a clock: the caller passes `now` and stores the result in feed.next_fetch_at.
#pragma once

#include <QtGlobal>

namespace tide::core {

// Returns the epoch second at which feed number `index` of a bulk import becomes due.
//
// Feeds 0..batch-1 are due at `now`, the next `batch` at `now + gapSec`, and so on: a
// 500-feed import dispatching in 20-feed batches spaced 15 s apart never opens more than one
// batch at a time (03 §3.3). `index` is the zero-based position in import order.
qint64 staggerNextFetch(int index, qint64 now, int batch = 20, int gapSec = 15);

}  // namespace tide::core
