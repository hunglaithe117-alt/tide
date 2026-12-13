---
phase: 2
name: net-scheduler
domain: backend
depth: L3
status: plan_pending_review
depends_on: [phase-1-foundation]
plan_review: pending
plan_revision_approved: null
approved_by: null
approved_at: null
exit_criteria_met: false
---

# Phase 2 — Network, scheduler, discovery

## Goal

A hostile-feed-tolerant HTTP layer, a scheduler that behaves on a laptop that sleeps, and
feed autodiscovery — all proven against a local server, with zero live-internet tests.

This phase can run in parallel with phase 3: it writes `src/net/`,
`src/services/fetch_scheduler.*`, `src/services/feed_finder.*`,
`src/services/favicon_service.*`, `tests/integration/test_http_*`; phase 3 writes
`src/core/`, `src/services/opml_service.*`, `tests/corpus/`. Both consume only T1.2 types.

## Why it exists

`03` carries the two budgets that make the app usable at 500 feeds (lane isolation, per-host
politeness) and the security boundary for untrusted input (SSRF, redirect laundering,
gzip bombs, 10 MB streaming cap). `08 §3` already enumerates the nine scenarios; this phase
owns all nine.

## Tasks

| # | Task | Blocking | Est. | `08 §3` coverage |
|---|---|---|---|---|
| T2.1 | [HttpFetcher core](tasks/T2.1-http-fetcher.md) | YES | 8 h | gzip, 25 MB bomb, timeout |
| T2.2 | [UrlGuard, manual redirects, SSRF](tasks/T2.2-url-guard-and-redirects.md) | YES | 6 h | 301/308, file:// redirect, loop |
| T2.3 | [LocalHttpFixture + scenario suite](tasks/T2.3-local-http-fixture.md) | YES | 5 h | all nine, as one harness |
| T2.4 | [Rate limiter and lane isolation](tasks/T2.4-rate-limiter-and-lanes.md) | YES | 4 h | lane isolation |
| T2.5 | [FetchScheduler state machine](tasks/T2.5-fetch-scheduler.md) | YES | 8 h | 304/429/404×3/410/5xx |
| T2.6 | [FeedFinder and FaviconService](tasks/T2.6-feed-finder-and-favicon.md) | NO | 6 h | discovery (feeds into `07`) |

## Exit criteria

- [ ] A simulated 25 MB/gzip-bomb stream aborts at ≤ 10.5 MB transferred with
      `FetchStatus::TooLarge`, bounded RSS.
- [ ] Six hung `Background` servers delay an `Interactive` fetch by < 100 ms.
- [ ] `file://`, `data://`, `http://127.0.0.1/`, `http://169.254.169.254/` and three RFC1918
      forms are blocked with `BlockedUrl` unless `allowLocalhost`/`allow_local_feeds` is on.
- [ ] 301/308 updates `feed.url`/`url_key`, detects collisions, and never downgrades HTTPS.
- [ ] 304, 429 (`Retry-After`), 410, 404×3, and 5xx backoff all match `03 §3.2`.
- [ ] OPML-style wake catch-up dispatches in batches of 20 spaced 15 s; sleep/lock/idle
      pauses are driven through the mock `IPowerAndActivityBridge`.

## Lanes

- Serial: T2.1 → T2.2 → T2.3 (fixture + 8 HTTP scenarios) → T2.4 (RateLimiter + lane isolation).
- Parallel after T2.4: T2.5 ∥ T2.6 (disjoint: `src/services/fetch_scheduler.*` vs
  `src/services/feed_finder.*`, `src/services/favicon_service.*`,
  `tests/integration/fixtures/discovery/`).

## Verification budget

| Claim | Check | Cap |
|---|---|---|
| Streaming cap and gzip-bomb defense | `ctest -R fetch_too_large` asserts `bytesRead ≤ 10.5 MB` and `TooLarge` | 1 h |
| Timeout discipline | trickle server (1 B/s) aborts at the configured deadline | 0.5 h |
| Redirect laundering blocked | `ctest -R redirect_guard` over 6 hop targets | 1 h |
| SSRF matrix | `ctest -R ssrf` with a table of 12 hosts | 1 h |
| Lane isolation | `ctest -R lane_isolation` p95 latency of one interactive fetch | 0.5 h |
| Scheduler transitions | `ctest -R scheduler` table-driven per `03 §3.2` row | 2 h |
| Discovery | `ctest -R feed_finder` link-rel + fallback paths + rejection | 1 h |

## Rollout / rollback

No persisted state beyond `feed.next_fetch_at`, which is recomputed on every successful or
failed fetch. Rolling back this phase leaves feeds permanently due, which the scheduler of
the previous build re-derives.

## Risks

- **Server behaviours differ from the fixture.** `LocalHttpFixture` must model `Retry-After`
  in both delta-seconds and RFC 1123 date form; a fixture that only does one hides a bug
  until a real server answers.
- **Power bridge pausing is untestable on a headless runner** — T2.5 takes the bridge as an
  injected mock; the real `power_bridge.mm` lands in `T5.6a`. Until then the scheduler's
  pause path is tested through the mock only, and that limit is recorded in task memory.

## Human review

Gate: nine scenarios green, with the fixture transcript quoted. Also confirm the polling
default (30 min) and the minimum (1 min) that the scheduler clamps to.
