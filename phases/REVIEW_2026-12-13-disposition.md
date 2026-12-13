# External review, 2026-12-13 — finding-by-finding disposition

Every finding from the phase 0/1 review is listed with what was done. "Fixed" means the code
changed and a test that fails without the change exists (the lanes reverted each fix and
re-ran its test). Two findings did not reproduce; they are marked as such rather than
silently closed.

Baseline after remediation: `ctest --preset conan-debug` **32/32**, `ctest --preset
conan-tsan` **32/32** with zero ThreadSanitizer reports, 0 warnings, bundle gate OK,
`run_smoke` OK, pin 12/12 (`449ccb0b30fc30169d4563a29023215e00200bae010848ef5a0d942104d343c8`),
schema PASS. The follow-up review's own findings are in the second-round section at the end.

## Critical

| # | Finding | Disposition |
|---|---|---|
| C1 | Recursive folder mark-read matched `feed_id` against folder ids | **Fixed.** `feed_id IN (SELECT id FROM feed WHERE folder_id IN (SELECT id FROM tree))`. Test `test_markread_recursive_folder_marks_only_feeds_inside_the_subtree` creates the outside feed first so its id collides with the folder id — the old predicate marks the wrong feed. |
| C2 | Mark-read ignored `Scope::Starred` / `PageFilter::starredOnly`, marking the whole database | **Fixed.** `is_starred = 1` added for the Starred scope and for any filtered view. Tests `test_markread_starred_scope_marks_only_starred_rows`, `test_markread_feed_with_starred_filter_marks_only_starred_rows` assert the *unmarked* rows too. |
| C3 | `BackupService` cross-thread `QPointer` UAF and null deref on auto-retry | **Fixed.** Retries are driven by `shared_ptr<State>` only; completion signals are posted with `QMetaObject::invokeMethod` inside the same mutex the destructor takes. Regression test destroys the service during a retry delay (SIGSEGV before, clean after). |

## Major

| # | Finding | Disposition |
|---|---|---|
| M1 | `01 §3.2` still prescribed the dead Conan-Qt spike and a Homebrew fallback | **Fixed.** Section rewritten to the resolved decision (Official Qt binaries, `TIDE_QT_PREFIX`, hard Homebrew failure). Re-pinned. |
| M2 | Sanitizer/fuzz presets incomplete | **Fixed.** `fuzz` gains `CMAKE_OBJCXX_COMPILER` + `CMAKE_EXE_LINKER_FLAGS`; ASan/TSan gain `CMAKE_OBJCXX_FLAGS`. `fuzz` is **unrun** — Homebrew LLVM is not installed (D-011). |
| M3 | Bundle TLS check accepted `libqcertonlybackend.dylib` | **Fixed.** Requires securetransport or openssl and names what it found. Proven by a tampered bundle copy: gate exits 1. |
| M4 | `--smoke` wrote the real `~/Library/Logs/Tide/tide.log` | **Fixed.** No file sink under `--smoke`; `TIDE_LOG_DIR` added for tests. Test runs the built app with a sandboxed `HOME` and asserts no log file. |
| M5 | `run_smoke.sh` only grepped for a substring | **Fixed.** Asserts exit 0, one stdout line, JSON, `smoke`, `schema_version`, `db` path and a byte-identical second run. |
| M6 | Purity gate bypasses (`$<...>`, imported aliases, `-framework`, missing audits) | **Fixed.** `LINK_ONLY` unwrapped, aliases resolved, imported interfaces recursed, first-party `-framework` names checked; `tide_platform_iface` and `tide_services→tide_platform_mac` audited. Four injected violations each stop the configure and name the edge. |
| M7 | Fragile MOC ownership for the `Q_OBJECT` bridge interfaces | **Fixed.** `tide_platform_iface` is a `STATIC` library compiling the six headers; `tide_tests`/`tide_bench` link the meta-objects without AppKit. Test `[bridge_moc]` connects a `QSignalSpy` across the interface. `01 §2` row updated, re-pinned. |
| M8 | `canonicalUrlKey` rejected all IPv6 literals | **Fixed.** The `toAce` step is skipped for a host containing `:`. |
| M9 | Query parameters were double-decoded (`%26`, `%3D`, `%23`, `%25`) and not idempotent | **Fixed.** Pairs are decoded for filtering/sorting and re-encoded exactly once. Table test covers the reserved set, duplicate keys, empty values and `canonicalUrlKey(canonicalUrlKey(x)) == canonicalUrlKey(x)`. |
| M10 | Settings validator accepted NaN/±Inf | **Fixed.** `std::isfinite` guard before the range comparison; `"nan"` and Non-finite double→int also rejected. |
| M11 | `redactUrlForLog` leaked the fragment (OAuth tokens live there) | **Fixed.** Fragment stripped; test asserts no `#`/`access_token`/secret survives. |
| M12 | `defaultMigrations()` could cache empty SQL before the resource initializer ran | **Fixed.** The table calls `initStorageResources()` before reading; proven by a static-initializer test that runs before `main()`. |
| M13 | Starvation counter incremented with an empty Background lane, inverting priority | **Fixed.** Increments only while Background work is queued, resets otherwise. Test asserts execution *order* after 19 idle Interactive commands. |
| M14 | `promise->finish()` ran before delta emission and stats | **Fixed.** Execute → emit deltas → record sample → finish. Test observes the signal spy from inside a `Sync` continuation. |
| M15 | `~Transaction()` rolled back a caller's outer transaction when `BEGIN` failed | **Fixed.** `finished_ = failure_.has_value()`. Test: inner `BEGIN` fails, outer commit still lands. |
| M16 | `SettingsStore::reapFinishedWrites()` OOB under re-entrancy | **Fixed.** Notifications are collected and emitted after the loop; `pending_` is appended before emitting. Test re-enters `set()` from the signal handler. |
| M17 | `backupNow()` hung forever when the engine was closing/unstarted | **Fixed.** `postAfter` returns `bool`; a refused post resolves the future with a failure. Also applied to the mid-attempt tick and to `RetentionService`. |
| M18 | `QFile::rename` refused an existing snapshot | **Fixed.** The destination is removed first; directory fsync kept. Two same-stamp backups now leave one valid snapshot. |
| M19 | `MaintenanceService::runOnce()` captured raw `this` in a queued command | **Fixed.** The destructor waits on the run futures; the queued lambda captures the services it needs. Test destroys the service right after `runOnce`. |
| M20 | `Logger::init()` lost the mandated pattern on re-init | **Fixed.** `set_pattern` is applied to every logger and the default logger. Test initialises twice and matches the format per line. |
| M21 | `parseNavigationArgument()` accepted remote/`javascript:` `.opml` URLs | **Fixed.** Only `file:` with a path or scheme-less text reaches the OPML importer. |

## Minor

| Finding | Disposition |
|---|---|
| Three settings lacked `>= 0` bounds (`protect_unread_days` disabled protection) | **Fixed**, with a test for each. |
| `articleDuplicateHash` sliced/lowercased before NFKC | **Fixed**: NFKC → lowercase → 512-code-point prefix. |
| `staggerNextFetch` had no tests | **Fixed**: `[schedule_math]`, 149 assertions. |
| `redactUrlForLog` appended `=` to valueless keys | **Fixed**. |
| `published_at = 0` for undated items | **Fixed**: falls back to `fetchedAt`, test asserts the sort position. |
| Duplicate GUID in one batch classified twice | **Fixed**: last occurrence wins, one list per id. |
| `TagRepository::attach()` used `INSERT OR IGNORE` | **Changed to `ON CONFLICT DO NOTHING`**, but the stated premise is **wrong**: SQLite does not let `OR IGNORE` swallow foreign-key violations (verified against the linked 3.55 build and the system CLI). The test pins the contract; it is not a regression test for a real bug. |
| `collapseDuplicates` ignored for Search scope | **Fixed**: rejected before the Search branch. |
| `RetentionService::dryRun` ignored `globalMax` | **Fixed**: `RetentionPreview::globalCandidateCount`, covered by a new test. |
| `test_retention_override_zero_keeps_every_row` was vacuous (200 rows vs cap 500) | **Fixed**: 600 rows, so ignoring the override would delete 100. |
| `Database::open` message typo, dead `StatementLeak` branch | **Fixed**. |
| `Logger::shutdown()` leaves the default logger holding a file sink | **Open, low risk** (one shutdown per process). Recorded, not fixed. |
| Six `qWarning` calls in `src/storage` bypassed the rotating log | **Fixed**: routed through `core::Logger`; `grep -rn "qWarning\|qDebug\|qCritical src/"` → 0. |
| `forward()` ignored `waitForBytesWritten`, no read cap, socket name could differ on symlinked paths | **Fixed**: partial-write detection, 8 KB cap with a test, `mkpath` then `canonicalFilePath`. |
| Missing tests: mark-read scopes, dead-receiver `then`, logger rotation, backup signals, `auto_vacuum != 2`, notification bridge | **Partly fixed**: mark-read scopes, notification bridge, `bridge_moc`, log pattern, retention dry-run. **Still open**: dead-receiver continuation, 5 MB rotation, backup signal delivery, `auto_vacuum != 2`. |
| Docs nits (`02 §1.1 position`, `05 §4.1` diagram, `08 §1` table, `OPEN_QUESTIONS` PQ-1/2/4) | **Fixed**, re-pinned. `00-scaffold-reference.md`'s `(24 L)` is a line count, not a path count — no mismatch. |
| Stale anchors | `src/core/tide_core.*` deleted; `net_anchor`/`ui_anchor` are still their targets' only TU. `services_anchor` is **not** that target's only TU and can be deleted at the next touch. |
| `build/dirty`, `build/probe` left behind | Removed. |
| Whole phase 0–1 tree uncommitted | Committed with the remediation (see `git log`). |

## Known issues carried forward

- The `fuzz` preset and the ASan preset are config-only here: Homebrew LLVM is absent (D-011,
  phase 8). TSan *is* built and run on every gate (`conan-tsan`, 32/32, zero reports); the
  earlier wording of this bullet wrongly lumped it in with the unrun presets.
- `staggerNextFetch`'s comment says a non-positive `batch` means "all due now", the code uses
  batch size 1. Semantics unchanged; decide when `FetchScheduler` (T2.5) consumes it.
- `08 §4` test 8 remains nominal until workers exist (T2.5/T8), as recorded in D-015.

## Follow-up review, 2026-12-13 (second round)

A second review checked `2f0db83`, the uncommitted leftovers, and the open TSan abort. Its
central correction was right and changed the diagnosis: the aborts were **not** a reference
capture. `finishAttempt()` already took `result` by value; the race TSan reported was the
queued callable itself — QtCore ships uninstrumented, so a payload copied into a
`QCallableObject` and read on the receiver's thread has no observed happens-before edge. The
repair keeps every byte of `BackupResult` behind the state `std::mutex` and posts only a method
name.

| # | Finding | Disposition |
|---|---|---|
| 1 | TSan abort: payload crossing a queued `invokeMethod` | **Fixed.** `BackupSharedState::pendingNotifications` + `drainQueued`, a private slot `drainNotifications()` invoked by name, and a raw owner pointer read under the mutex. `ctest --preset conan-tsan` 32/32, zero reports (was 30/32 with 9 warnings). |
| 2 | `releaseResources()` ran before the `inFlight` check, outside the mutex | **Fixed.** The attempt check comes first and the handles are released inside the lock, so the cancel hook and a refused-post caller cannot finish the same handle twice. |
| 3 | `promise->finish()` under the state mutex deadlocked a `Sync` continuation | **Fixed.** The promise is moved out and completed after the lock; a continuation may now call `inFlight()`/`lastResult()`. |
| 4 | Snapshot publish was `QFile::remove` + `QFile::rename`, not atomic | **Fixed.** One POSIX `::rename()`, which replaces the destination atomically; `02 §6.3` wording now matches the code. |
| 5 | `dryRun()` summed raw totals for the global cap | **Fixed.** Surviving rows = `total - perFeedCandidates`, matching `run()`'s post-per-feed count. Test `test_retention_dry_run_global_count_counts_rows_the_per_feed_pass_leaves`. |
| 6 | `Logger::shutdown()` left `"app"` (and its open file) in spdlog's registry | **Fixed.** `spdlog::drop_all()` before installing the null default; test asserts `spdlog::get("app") == nullptr` after shutdown. |
| 7 | Five orphaned `src/storage/*.cpp` duplicates (one stale) | **Deleted** (`article_repository`, `ingest`, `retention_service`, `tag_repository`, `transaction`). Only the `repositories/` and `services/` copies are in the build. |
| 8 | `TidePurity.cmake`: dead alias branch; `$<LINK_ONLY:-framework AppKit>` slid past | **Fixed.** The walk redirects to the resolved target whenever the name changed, and each edge is unwrapped before the framework match. `tide_platform_mac` is now forbidden in every Gui-free audit. |
| 9 | `tide_tests` had no build edge on `tide_app` | **Fixed.** `add_dependencies(tide_tests tide_app)` (a `TARGET_FILE` in a compile definition is not an edge, CMP0112). |
| 10 | `fuzz` preset missing `CMAKE_OBJCXX_FLAGS` and `-fno-sanitize-recover=all` | **Fixed**, config-only (still unrun, D-011). |
| 11 | `articleDuplicateHash()` folded the title's case before NFKC | **Fixed.** NFKC → lowercase, same order as the body. Test pins `"Apple Silicon™"` == `"apple siliconTM"`. |
| 12 | `SingleInstanceGuard` forwarded with one `waitForBytesWritten`, read unbounded | **Fixed.** The write loops until empty or timeout; `readyRead` reads only what the limit still allows. |
| 13 | `MaintenanceService::runs_` grew without bound | **Fixed.** Finished runs are pruned before each append; the destructor then waits only on genuinely in-flight runs. The wait itself stays — it is what keeps `backup_`/`fetchLogSchedule_` alive. |
| 14 | `addCancelHook()` before `start()` was silently dropped | **Fixed.** The engine queues hooks and installs them when it creates the thread. Test `test_cancel_hook_registered_before_start_still_runs_at_close`. |
| 15 | `collapseDuplicates` rejection had no test | **Fixed.** `test_queries_reject_collapse_duplicates_including_search_scope` (guards the ordering ahead of the Search branch). |
| 16 | `00-scaffold-reference.md`: 12/8/4 sums to 24, not 26; sanitizer cited as `T3.4` | **Fixed** to 16/6/4 and `T3.3`, matching the table and `phase-3/tasks/T3.3-html-sanitizer.md`. |
| 17 | `build/probe/` present again | Removed. |

Both disputed claims are now settled the same way: `INSERT OR IGNORE` does not swallow
foreign-key violations (the review retracted it), and the scaffold doc's counts were genuinely
wrong (the earlier disposition misread the line as a different one — the review is right here).

Not addressed, deliberately:

- `Logger::init()`/`shutdown()` racing a live `StorageEngine`'s `spdlog::warn` calls. Recording
  a warning from the storage thread reads `default_logger_raw()` without a lock; today the two
  cannot overlap (main calls `shutdown()` after `run()` returns), and the fix belongs with the
  phase-4 `AppController` lifetime, not here.
- The 120 s worst-case wait in `~MaintenanceService()` when it is destroyed before `close()`.
  Pruning bounds the vector; the wait itself is the lifetime guarantee.
