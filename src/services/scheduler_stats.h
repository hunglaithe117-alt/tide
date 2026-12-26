#pragma once

#include <QtGlobal>

namespace tide::services {

// For the status bar and diagnostics.
struct SchedulerStats {
    int dueNow = 0;  // Feeds the last tick found due, at most one query page.
    int inFlight = 0;
    bool paused = false;
    qint64 lastTickAt = 0;  // Epoch seconds.
};

}  // namespace tide::services
