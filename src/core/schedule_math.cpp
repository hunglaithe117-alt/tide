#include "core/schedule_math.h"

namespace tide::core {

qint64 staggerNextFetch(int index, qint64 now, int batch, int gapSec) {
    // A non-positive batch or gap cannot express a stagger; treat it as "one batch, no gap"
    // so a misconfigured caller degrades to "everything due now" instead of dividing by zero.
    const qint64 safeBatch = batch > 0 ? static_cast<qint64>(batch) : 1;
    const qint64 safeGap = gapSec > 0 ? static_cast<qint64>(gapSec) : 0;
    const qint64 safeIndex = index > 0 ? static_cast<qint64>(index) : 0;
    return now + (safeIndex / safeBatch) * safeGap;
}

}  // namespace tide::core
