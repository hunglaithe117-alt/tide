---
phase: 1
name: foundation
domain: backend
depth: L3
status: approved
depends_on: [phase-0-precheck]
plan_review: approved
plan_revision_approved: 2
approved_by: hunglai
approved_at: 2026-12-13
exit_criteria_met: true
closed_at: 2026-12-13
---

# Phase 1 — Foundation (target graph, storage, logging, lifecycle)

## Goal

Turn the frozen design into the skeleton every later phase compiles against: the enforced
CMake target DAG, the domain types, the single-thread SQLite engine with its two-lane
priority queue, migrations, the ten verified queries, retention/backup maintenance, and the
app lifecycle (logging with redaction, single instance). No UI, no network.

This phase delivers the two contracts the rest of the plan depends on: `tide::*` value types
(§6 of the plan README) and `StorageEngine::submit()`.

## Why it exists

`02` is the only spec whose failure is unrecoverable — schema, retention and backup touch
user data. `08 §4` already enumerates eight storage integration tests; this phase owns all
eight. It also settles `tide_services`' relationship to Qt (D-004) before any widget exists
to tempt a shortcut.

## Tasks

| # | Task | Blocking | Est. | `08 §4` coverage |
|---|---|---|---|---|
| T1.1 | [Target graph + platform interfaces + purity gate](tasks/T1.1-target-graph-and-platform-interfaces.md) | YES | 4 h | — |
| T1.2 | [Core types, URL/hash algorithms, settings schema](tasks/T1.2-core-types-and-algorithms.md) | YES | 5 h | — |
| T1.3 | [Database open, pragmas, migration runner](tasks/T1.3-database-open-and-migrations.md) | YES | 5 h | test 1, 3 |
| T1.4 | [Two-lane storage engine and shutdown](tasks/T1.4-two-lane-storage-engine.md) | YES | 6 h | test 5, 8 |
| T1.5 | [Repositories, verified queries, idempotent ingest](tasks/T1.5-repositories-and-queries.md) | YES | 8 h | test 2, 3, 4 |
| T1.6 | [Retention, maintenance, bounded backup](tasks/T1.6-retention-maintenance-backup.md) | YES | 6 h | test 6, 7 |
| T1.7 | [Logging with redaction, single instance, IPC](tasks/T1.7-logging-and-single-instance.md) | NO | 4 h | — |

## Exit criteria

- [x] `tide_core` links without `Qt6::Gui`, `Qt6::Widgets`, `Qt6::Network`, `SQLite3`
      (purity gate in CI, not a convention). — T1.1: configure-time audit + `purity_happy`
      + `layer_purity_*_negative`.
- [x] `tide_services` links without `Qt6::Gui`/`Qt6::Widgets`; `ImageCache`-shaped code
      cannot compile there (D-004). — T1.1: `layer_purity_services_negative` rejects
      `<QImage>` with `'QImage' file not found`.
- [x] `08 §4` tests 1–8 exist and pass on `ctest --preset conan-debug`.
      (1 `migration`, 2 `ingest`, 3 `pragmas` + `migration` + `cascade`, 4 `keyset`, 5 `two_lane`,
      6 `retention`, 7 `backup`, 8 `shutdown`/`cancel`. Test 8 is *nominal* until phase 2: the
      suites drive an idle engine, so "close() while workers are active" is re-listed in T2.5
      and T8.)
- [x] Every one of `02 §5`'s ten queries is asserted to use its intended index
      (`EXPLAIN QUERY PLAN`, zero bare `SCAN article` without `USING INDEX`).
      (`test_queries`: 14 golden plan strings captured from sqlite 3.55 — not hand-written —
      plus version-independent intent cases, `INDEXED BY idx_article_page` for Folder/Tag, and
      `test_queries_ordered_pages_never_sort_through_a_temp_btree`. Re-capture after phase 2/3
      insert volume changes `sqlite_stat1`.)
- [x] Live `SettingsStore` loads/saves `setting` rows and emits `settingChanged` signals.
      (`settings_store`: defaults prefilled, a persisted change survives a reload, an
      out-of-range value is rejected with the schema default, and the change signal fires.)
- [x] Retention never deletes starred rows or unread rows fetched in the last 30 days; `0`
      means unlimited. (`retention`: starred + windowed rows survive; `retention_override = 0`
      keeps every row; D-014 counting cases 600/150/500 → 100 and 600/550/500 → 0; global cap
      deletes exactly the four oldest rows across two feeds.)
- [x] A backup taken during active writes opens standalone and passes both integrity checks.
      (`backup`: 10 write commands interleave with an 8-page-per-tick backup; the finished
      snapshot reopens with `Database::open` and passes `integrity_check` and the FTS
      `integrity-check`; cap, rotation and cancel-hook cases alongside.)
- [x] Logs never contain a secret or a URL userinfo/`token=`/`key=`/`sig=`/`auth=` value
      (unit-tested `redactUrlForLog`). (`redact` + `log_redaction`: userinfo stripped, the four
      query keys masked, webhook hosts reduced to `scheme://host/***`, and a lint that flags a
      URL logged without the helper.)

## Lanes

- **Serial:** T1.1 → T1.2 → T1.3 → T1.4.
- **Parallel batch:** T1.5 ∥ T1.7 once T1.4 lands (disjoint: `src/storage/repositories/`,
  `tests/integration/` vs `src/app/`, `src/core/log*`).
- **T1.6 starts after T1.5** (needs prune queries and the delta emitter).

## Verification budget

| Claim | Check | Cap |
|---|---|---|
| Layer boundaries are enforced by the linker, not review | `ctest -R purity` builds a TU that includes a Gui header inside `tide_core` and must fail; happy path links | 1 h |
| Migrations are atomic and idempotent | `ctest -R migration` (test 1) + a corrupt-middle migration case asserting rollback leaves `schema_version = 0` | 1.5 h |
| Ingest is idempotent and FTS-consistent | `ctest -R ingest` (test 2) + `integrity-check` after insert/update/delete | 1.5 h |
| Interactive work preempts background work | `ctest -R priority` (test 5) with 20 queued background batches | 1 h |
| Keyset paging is stable under concurrent inserts | `ctest -R keyset` (test 4): pages 1→2→3 with 20 newer inserts, zero skips/dupes | 1 h |
| Retention honours protection rules | `ctest -R retention` (test 6) incl. `retention_override = 0` and starved `published_at` | 1 h |
| Backup is consistent and non-blocking | `ctest -R backup` (test 7) verify snapshot + `wal_checkpoint` after | 1 h |
| Shutdown has no UAF/deadlock | `ctest -R shutdown` under TSan (test 8) | 1 h |
| Secrets never reach logs | `ctest -R redact` | 0.5 h |

## Rollout / rollback

`tide.db` is created at `~/Library/Application Support/Tide/` on first run. No migration
from a released version exists yet, so rollback = delete the dev data directory
(`TIDE_DATA_DIR` in tests). From phase 4 onward the schema is additive-only until M5.

## Risks

- **L1 vs L2 cache semantic drift**: `ArticleListItem` must never carry `content_html`
  (`02 §1.1`). Mitigation: T1.2's projection struct has no such field, and T1.5's page query
  is asserted to select only the projection columns.
- **`QPromise` misuse** (resolving twice, resolving from the wrong thread) is the most
  likely defect class here. Mitigation: T1.4 wraps submission in a single helper; no task
  calls `QPromise` directly.
- **Prepared-statement cache leak** across `close()`: T1.4 finalizes every statement the cache
  owns and the test asserts the cache is empty plus a clean `sqlite3_close_v2`. A raw
  `sqlite3_next_stmt() == nullptr` is not assertable: SQLite 3.55's FTS5 module keeps three of
  its own statements prepared for the connection's lifetime (D-014).

## Human review

Gate: do the eight storage tests pass with quoted output, and is the `submit()` contract the
one you want every later phase to use? See [USER_FEEDBACK.md](../USER_FEEDBACK.md).

## Closure

Phase 1 is closed on the settled tree. Everything below ran after the last edit, not before:

| Gate | Result |
|---|---|
| `cmake --preset conan-debug` → build → `ctest` | configure 0, build 0 warnings, **32/32** |
| `cmake --preset conan-tsan` → build → `ctest` | configure 0, build 0 warnings, **32/32**, zero ThreadSanitizer reports |
| `bash scripts/verify_bundle.sh build/Debug/Tide.app` | `OK` |
| `bash tests/run_smoke.sh …` | exit 0, one JSON line, identical second run |
| `bash scripts/verify_schema.sh` | `PASS` |
| `phases/source/SHA256SUMS` | 12/12, `449ccb0b30fc30169d4563a29023215e00200bae010848ef5a0d942104d343c8` |

Two external review rounds were dispositioned before closure
([record](../REVIEW_2026-12-13-disposition.md), decisions D-016 and D-017). The TSan gate is
what kept this phase open: a cross-thread notification payload was aborting `unit` and
`backup`. Debug green while TSan aborts is not a pass, and the repair is recorded in D-017.

Carried forward, unchanged from D-015/D-017: the `fuzz` and ASan presets are config-only
(Homebrew LLVM absent, D-011); `08 §4` test 8 is nominal until workers exist (T2.5/T8);
`staggerNextFetch`'s non-positive-batch semantics are decided when `FetchScheduler` consumes it.
