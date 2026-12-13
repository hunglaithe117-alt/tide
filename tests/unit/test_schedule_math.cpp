// staggerNextFetch() pacing from 03 §3.3: a bulk import is dispatched in batches of `batch`
// feeds, and consecutive batches are `gapSec` apart. Expected values are derived from that
// contract, not from re-running the arithmetic.
#include <catch2/catch_test_macros.hpp>

#include <QtGlobal>

#include "core/schedule_math.h"

using tide::core::staggerNextFetch;

namespace {

constexpr qint64 kNow = 1'700'000'000;

}  // namespace

TEST_CASE("test_stagger_next_fetch_puts_every_feed_of_a_batch_on_the_same_second",
          "[schedule_math]") {
    // The default batch is 20 and the default gap 15 s: the gap separates batches, it is not a
    // per-feed offset.
    for (int index = 0; index < 20; ++index) {
        REQUIRE(staggerNextFetch(index, kNow) == kNow);
    }
    for (int index = 20; index < 40; ++index) {
        REQUIRE(staggerNextFetch(index, kNow) == kNow + 15);
    }
}

TEST_CASE("test_stagger_next_fetch_opens_a_new_batch_at_the_batch_size", "[schedule_math]") {
    REQUIRE(staggerNextFetch(19, kNow, 20, 15) == kNow);
    REQUIRE(staggerNextFetch(20, kNow, 20, 15) == kNow + 15);
    REQUIRE(staggerNextFetch(39, kNow, 20, 15) == kNow + 15);
    REQUIRE(staggerNextFetch(40, kNow, 20, 15) == kNow + 30);

    // The batch size and gap are the caller's; nothing is hard-coded.
    REQUIRE(staggerNextFetch(4, kNow, 5, 60) == kNow);
    REQUIRE(staggerNextFetch(5, kNow, 5, 60) == kNow + 60);
}

TEST_CASE("test_stagger_next_fetch_first_feed_is_due_now", "[schedule_math]") {
    REQUIRE(staggerNextFetch(0, kNow) == kNow);
}

TEST_CASE("test_stagger_next_fetch_degrades_to_one_batch_without_a_gap", "[schedule_math]") {
    // A misconfigured gap or index must not postpone the import: no gap means everything is
    // due at once, and a negative index is the first feed.
    REQUIRE(staggerNextFetch(7, kNow, 20, 0) == kNow);
    REQUIRE(staggerNextFetch(-1, kNow) == kNow);
}

TEST_CASE("test_stagger_next_fetch_is_monotonic_across_100_feeds", "[schedule_math]") {
    qint64 previous = staggerNextFetch(0, kNow);
    for (int index = 1; index < 100; ++index) {
        const qint64 due = staggerNextFetch(index, kNow);
        REQUIRE(due >= previous);
        previous = due;
    }

    // Five batches open at now, now+15, now+30, now+45 and now+60.
    REQUIRE(staggerNextFetch(99, kNow) == kNow + 4 * 15);
}
