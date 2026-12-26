# Decisions — append-only

Decisions carried from the design suite are restated here only where the plan depends on
them or where the plan changes them. Dates are the date the decision entered this plan.

`accepted` = agreed by the user. `proposed` = plan default, becomes `accepted` with plan
approval.

---

## D-001 — Stack: C++20 + Qt 6 Widgets · accepted (pre-existing mandate)

Carried from `architecture.md` §2 constraints. Not re-litigated. Consequence for the plan:
phases 1–3 must stay free of `Qt6::Gui`/`Qt6::Widgets` so `tide_tests` runs headless.

## D-002 — Qt sourced from the official Qt Online Installer · accepted 2026-12-13 (user)

Closes ADR-007 (`01 §3`). Conan 2 manages `sqlite3/3.55.0` (FTS5 on), `libxml2/2.15.4`,
`lexbor/3.0.0`, `spdlog/1.17.0`, `catch2/3.16.1` — all verified present in ConanCenter.
Qt is supplied via `CMAKE_PREFIX_PATH` (e.g. `~/Qt/6.12.1/macos`).

Reasons: this machine has Command Line Tools only (Apple clang 16.0.0) and no full Xcode,
so a Conan Qt source build is impossible; ConanCenter Qt binaries target apple-clang 17;
the official installer gives a supported `macdeployqt` baseline for phase 0 / phase 4 / phase 8.

Consequences: `CMakePresets.json` must assert the Qt prefix actually used (no silent
Homebrew fallback — Homebrew `qt 6.12.1` remains installed and would otherwise be picked
up); LGPLv3 dynamic-linking compliance (`01 §4.2`) is satisfied by the official build plus
an `About → Third-Party Licenses` dialog (`T5.6c`).

**Evidence (T0.2, 2026-12-13):** Official Qt 6.12.1 binaries installed to
`/Users/hunglai/Qt/6.12.1/macos` with `aqtinstall 3.3.0` (`download.qt.io`, no Qt account).
`scripts/probe_link.sh` links Official Qt + the five Conan libraries in one binary and prints:
`qt=6.12.1 sqlite=3.55.0 libxml2=2.15.4 spdlog=1.17.0 fts5=1` (exit 0). The Homebrew guard
fails configuration with `Qt6 resolved under Homebrew: Qt6_DIR='/opt/homebrew/opt/qt/...'`
when `-DTIDE_QT_PREFIX=/opt/homebrew/opt/qt` is forced.

## D-003 — Scaffold `wip/pass-1` is reference-only · accepted 2026-12-13 (user)

It builds a single `tide_app` target linking Core/Gui/Widgets/Network/SQLite, and
`src/core/html_utils.cpp` uses `QTextDocument` — both banned by `01 §2` and `04 §2`. Phase 1
writes the target graph from the design; at most `feed_parser.cpp` and `database.cpp`
idioms are read for reference, never merged.

**Evidence (T0.5, 2026-12-13):** branch `wip/pass-1` at `d9d5c6f` (26 paths, 1,383 source
lines). Per-file verdicts in `docs/design/00-scaffold-reference.md`; the branch is parked
with no further commits.

## D-004 — `ImageCache` and `FaviconService` decoding moves to the UI layer · accepted 2026-12-13

`01 §2` forbids `Qt6::Gui` in `tide_services`; `QImage`/`QImageReader`/`QPixmap` are
Gui-only (verified against Qt 6.12.1 headers). Resolution:
- `FaviconService` fetches raw bytes (`tide_services`) and hands them to `IIconDecoder`
  implemented in `tide_ui` (`src/ui/icon_decoder_qt.*`, T4.5b) for 64×64 PNG downscale.
- `ImageCache` separates disk LRU metadata/fetching from `tide_ui`'s `QCache<QUrl, QImage>`
  (32 MB RAM, 1600 px clamp, dedicated `ImageDecoder` — never conflated with 64×64 `IIconDecoder`).
- `tide_tests` keeps no Gui dependency.

## D-005 — Distribution: Developer ID, hardened runtime, not sandboxed (v1) · accepted 2026-12-13 (plan approval)

Notarization is required (`01 §4.2`) for both `Tide.app` and the shipping `.dmg`, while
sandboxing is out of scope for v1. Sandbox would force security-scoped bookmarks for
`PublishService` output directories (`07 §6`) and for `.opml` files opened from Finder
(`01 §7`). Recorded as **ADR-008** in `docs/architecture.md` §7 (T0.1). Revisit before any
Mac App Store attempt.

## D-006 — IMAP gets its own session in `tide_net` · accepted 2026-12-13

`07 §4` places IMAPS inside `src/services/sources/`, but every network call routes through
`tide_net` (`01 §2`, `03 §1`). `tide_net` gains `ImapSession` + `ImapProtocol` (T7.4a) with
`UrlGuard` SSRF protection, TLS verification (test-only CA injection for `LocalImapFixture`),
and timeout discipline matching `HttpFetcher`. `ImapAdapter` (T7.4b) lives in `tide_services`
as pure MIME/protocol translation returning `SourceFetchResult{..., updatedSourceConfigJson}`
with zero DB writes and zero HTML sanitization inside the adapter.

## D-007 — Rule regex safety: `QRegularExpression` + PCRE2 `MATCH_LIMIT` + watchdog · accepted 2026-12-13 (user)

`07 §1.2` originally claimed an explicit Qt PCRE2 step-limit setter; Qt 6.12.1
`QRegularExpression` exposes no per-call timeout or step-limit API. We deliberately keep
`QRegularExpression` rather than adding `re2` (which pulls Abseil into Conan and risks
missing Apple Clang 16 binaries while dropping PCRE2 syntax users expect). Real defense:
1. Pattern length ≤ 512 chars, rule tree depth ≤ 8, subject sliced to first 32 KB.
2. Rely on Qt's bundled PCRE2 compiled-in `MATCH_LIMIT` (aborts pathological backtracking
   cleanly as non-match/error without hanging).
3. Run rule evaluation on the parse pool with a 25 ms `ruleSlow` watchdog reporting slow
   rules to `FeedDiagnosticsDialog`.
4. Verify in T6.1 with a genuinely backtracking payload (`"(a+)+$"` against `QString(26, 'a') + "!"`,
   NOT pure `'a'`s which match in O(n)).

## D-008 — Nightly backup runs in a bounded window after vacuum · accepted 2026-12-13

`02 §6.3` originally interleaved `incremental_vacuum` and a multi-tick `sqlite3_backup_step`;
the backup holds a read transaction for its whole duration, blocking vacuum, WAL checkpoint,
and `close()`'s `wal_checkpoint(TRUNCATE)` (`02 §4.1`). Order becomes: FTS integrity →
`incremental_vacuum` → `optimize` → bounded backup (hard 120 s wall-clock cap; cancel and
retry next idle if exceeded) → rotation. Shutdown cancels any in-flight backup before
checkpointing.

## D-009 — Schema deltas before `001_init.sql` is frozen · accepted 2026-12-13 (amended rev 2)

Applied to `docs/schema.sql` and `resources/migrations/001_init.sql` in T0.3:

| Delta | Change |
|---|---|
| D-009.1 | `enclosure` gains `UNIQUE(article_id, url)`; ingest replaces the enclosure set per article |
| D-009.2 | `sync_dirty`: make `article_id INTEGER NULL REFERENCES article(id) ON DELETE CASCADE`, widen `op CHECK` to `('read','unread','star','unstar','subscribe','unsubscribe','folder')`, add `target_url TEXT` and `payload_json TEXT`, and add a table `CHECK` requiring `article_id IS NOT NULL` for article ops and `target_url IS NOT NULL` (or `payload_json`) for subscription/folder ops (so local feed deletion never loses the URL needed by FreshRSS `unsubscribe`) |
| D-009.3 | `idx_article_starred` becomes `WHERE is_starred = 1 AND is_hidden = 0` |
| D-009.4 | `feed.position INTEGER NOT NULL DEFAULT 0` and `idx_feed_folder ON feed (folder_id, position)` |
| D-009.5 | Folder delete dialog reports the rule count that will cascade |

## D-010 — Spec defects corrected in phase 0 (T0.1) · accepted 2026-12-13 (amended rev 2)

T0.1 amends the pinned design copy and mirrors into `docs/` for:
- ADR-007 (Official Qt installer) + new **ADR-008** (unsandboxed Developer ID + hardened runtime + `.dmg` notarization).
- `01 §2`: drop unused `Qt6::Xml`, add `tide_bench` target, document D-004 (`ImageCache` / `FaviconService` UI decode split).
- `01 §3.3`: clarify `trusted_schema = 1` as a runtime feature-enable check (not a security boundary) alongside `ENABLE_FTS5` and `foreign_keys`.
- `01 §4.2`: add `--smoke` contract, `Contents/PlugIns/**/*.dylib` scan, `CFBundleDocumentTypes` (`.opml`), and `About → Third-Party Licenses`.
- `02 §1.1`: add `hasTags` bool to `ArticleListItem`; `02 §6.3`: backup order (D-008).
- `03 §1.1` / `architecture.md §5`: align `AiService` on `FetchLane::Interactive`; `03 §1.2`: add `FetchKind`.
- `05 §5`: clarify open-marks-read (explicit, undoable) vs no mark-on-scroll; `05 §7.2`: add `reading.mark_duplicates_read` and `shortcuts.*`.
- `06 §7`: drop orphaned `IUrlSchemeBridge` (Qt `QFileOpenEvent` handles `tide://` and `.opml` directly).
- `07 §1.2`: D-007 regex safety + post-`COMMIT` notification dispatch; `07 §4`: IMAP `EXAMINE` (read-only) instead of `SELECT`.

## D-011 — Fuzzing toolchain: Homebrew LLVM (`fuzz` preset) · accepted 2026-12-13 (user)

Verified on disk that Apple Clang 16.0.0 Command Line Tools ships no `libclang_rt.fuzzer_osx.a`,
so `-fsanitize=fuzzer` cannot link with CLT. T0.2 adds a dedicated `fuzz` CMake preset
targeting Homebrew LLVM (`/opt/homebrew/opt/llvm/bin/clang++`), and T8.1 builds/runs all
four `libFuzzer` targets + ASan/UBSan with that preset.

## D-012 — Plan revision 2 splits & restored deliverables · accepted 2026-12-13 (user)

To eliminate oversized multi-domain tasks, parallel-lane collisions, and dropped deliverables
found in the `plan_revision: 1` audit:
- Split `T4.5` → `T4.5a` (backend `IngestPipeline` + CLI `--import-opml --smoke-import`) and `T4.5b` (UI `AddFeedDialog`, `ImportReportDialog`, `icon_decoder_qt`, OPML export).
- Split `T5.6` → `T5.6a` (all 5 macOS bridges: `power`, `notification`, `dock_badge`, `login_item`, `keychain`), `T5.6b` (`NotesDrawer` + `NotificationService`), `T5.6c` (`PreferencesDialog`, `FeedSettingsDialog`, `FeedDiagnosticsDialog`, `About/Licenses`, themes).
- Split `T6.6` → `T6.6a` (`Briefing` + `Dashboard`) and `T6.6b` (`speech_bridge.mm` + `TtsBar`).
- Split `T7.4` → `T7.4a` (`tide_net`: `ImapProtocol`, `ImapSession`, `LocalImapFixture`) and `T7.4b` (`tide_services`: MIME decoder + `ImapAdapter`).
- Moved live `SettingsStore` into `T1.5` so Phase 4 can consume it cleanly.
- Added missing Phase 7 repositories (`OutboxRepository`, `PublishTargetRepository`, `ArticleAiRepository`, `SyncRepository`) and `SourceRegistry` → `FetchScheduler`/`IngestPipeline` wiring in `T7.1`.

## D-013 — Layer purity is enforced by a failing compile plus a configure-time link audit · accepted 2026-12-13 (T1.1)

`01 §2`'s prohibitions are gate-enforced instead of review-enforced, in two complementary
halves:

- `cmake/TidePurity.cmake` walks the target's `LINK_LIBRARIES` and, from there,
  `INTERFACE_LINK_LIBRARIES`, and stops the configure when `tide_core`, `tide_storage`,
  `tide_net`, `tide_services` or `tide_tests` reach a forbidden module. Private links of a
  dependency are not counted, so `tide_services` reaching `tide_storage` (whose `SQLite3` link
  stays private) is legal.
- `tests/abi/` compiles a TU that includes `<QImage>` against `tide_core` and against
  `tide_services` (`EXCLUDE_FROM_ALL`, built on demand by `layer_purity_*_negative`) and
  asserts the compile fails with `'QImage' file not found`, not merely a non-zero exit: a
  broken toolchain must not make the gate pass silently.

Consequence recorded for later phases: the bridge interfaces live in `namespace tide::platform`
(`src/platform/interfaces/*.h`) with `06 §1`–§6's signatures unchanged; `T5.6a`/`T6.6b`
implement them inside that namespace rather than at global scope. Q_OBJECT interfaces need a
target that lists the header so AUTOMOC emits their meta-object code; `tide_platform_mac`
does that for the app, and a test binary lists the header it mocks.

## D-014 — Phase-1 storage contracts settled before implementation · accepted 2026-12-13 (T1.1 groundwork + oracle gate 1)

An oracle design review of T1.3–T1.7 found four blockers inside tasks that the plan already
marks blocking. Each is resolved in the owning task file under "Corrections — oracle gate
2026-12-13", which overrides the original steps:

- **Migrations are a compiled-in table** (`MigrationRunner(std::span<const Migration>)`), not a
  runtime `.qrc` read, so tests can inject corrupt SQL; `resources.qrc` moves into
  `tide_storage` and the test-visibility gap is closed by `Database::statementCount()/
  integrityCheck()/walCheckpoint()` rather than by linking `SQLite3` into `tide_tests`.
- **The storage thread is a hand-rolled loop** with no `exec()`/`QTimer`, `Database` built
  inside `run()`, signals on a storage-thread-owned `StorageSignals`, and a
  `postAfter(priority, delay, fn)` used by T1.6's paged backup.
- **`close()` drops queued Background work before the WAL checkpoint** (a queued backup tick
  would otherwise silently defeat it, D-008) and runs Interactive work to completion.
- **EXPLAIN assertions are golden plan strings**, with `INDEXED BY idx_article_page` for
  Folder/Tag scopes and Folder×Unread / Feed×Starred added, because the natural formulation
  produces `USE TEMP B-TREE FOR ORDER BY` and breaks the ordered-keyset promise.

Also settled: retention limit counts all surviving rows of a feed (protected rows included, so
a feed whose starred rows alone exceed the limit is not pruned); backup capacity reserves
`(keep+1)×(page_count×page_size) + 256 MB` and fsyncs the directory after rename; the log level
comes from CLI/env in phase 1 because `SettingsStore` does not exist yet in that lane; and
`IngestDelta` drops `removedIds`, which had no producer — ingest is upsert-only and removals are
reported by retention through the engine's `articlesRemoved` signal.

`02 §6.1` (retention counting) and `02 §4` (backup reservation) still carry the older, vaguer
wording; the drift protocol (§9) will fold these two sentences into the pinned copy when phase 1
closes, so the spec and the code do not disagree.

## D-015 — Phase-1 gate review: dispositions · accepted 2026-12-13 (oracle gate, attempt 1)

The phase-1 gate found no defect in the shipped code: no UAF, deadlock or data-loss path, and
the storage tests assert spec-derived values. It held the gate on documentation drift, which is
now folded (`02 §4.1` command-context/close order, `02 §6.1` counting rule, the README
statement-cache promise). The findings that belong to later work are recorded here so they are
not rediscovered:

- **`08 §4` test 8 is nominal until phase 2.** No network or parse worker exists, so
  `shutdown`/`cancel` drive an idle engine. "Close while workers are active" is re-listed in
  T2.5 and T8, and the phase-1 criterion is ticked with that caveat.
- **`collapseDuplicates` fails loudly instead of silently doing nothing.** `buildPageQuery`
  returns a `StorageError` when the flag is set; the collapse (window function over
  `article.hash`) belongs to the article model in phase 4. `reading.collapse_duplicates`
  defaults `true`, so a wiring mistake now surfaces at the first page load.
- **Golden plan strings must be re-captured after phase 2/3 insert volume.** They were captured
  on an empty database with no `sqlite_stat1`, and maintenance runs `PRAGMA optimize`; the
  version-independent intent cases stay, the strings get re-captured, and the
  no-temp-btree rule keeps applying to the nine date-ordered pages only.
- **`INSERT OR IGNORE` for enclosures stays until an enclosure row is visible** (T4 detail),
  then one `ON CONFLICT(article_id,url) DO UPDATE` pays the stale mime/title/length debt.
- **Folder depth > 32 stays silently truncated in SQL**, with the comment corrected; T3.5's
  OPML import and T5.2's folder move must refuse the depth, and T5.2 must also guard cycles
  (the schema forbids self-parenting only).
- **`SettingsStore::set()` restore-on-failure is wrong when two writes on one key are pending**,
  and a canceled write leaves the cache changed but unpersisted. Pay at M2, when a toast/undo
  path makes it visible.
- **`Database::open` + `MigrationRunner` is assembled at five sites** and `StorageEngine::start()`
  does not migrate; one `openReady()` helper lands before T4.1 writes the sixth.
- `addCancelHook` has no removal, so a second `BackupService` on one engine would leave a stale
  hook. Acceptable while one service exists; note it beside T4.1's composition root.
- The `auto_vacuum != 2` fatal message gains the remedy ("this file predates auto_vacuum; delete
  and re-sync").

Follow-up: the missing `08 §4` test-3 mutation landed as `tests/integration/test_cascade.cpp` —
feed delete inside an engine command, with pre-delete assertions so the case cannot pass
vacuously; articles, enclosures, `article_tag` rows and FTS tokens all disappear, the folder and
tag rows survive, and `Database::integrityCheck()` stays clean. It needed one additive
`ArticleRepository::enclosureCount` because `detail()` returns early for a missing article row,
so no repository could observe the child rows.

## D-016 — External review remediation, phase 0/1 · accepted 2026-12-13

A third-party review of phases 0–1 reported 3 critical, 20 major and 52 minor findings. All
critical and major items are fixed or explicitly dispositioned in
[`REVIEW_2026-12-13-disposition.md`](REVIEW_2026-12-13-disposition.md); the minors that remain
(dead-receiver continuation test, 5 MB log rotation, backup signal delivery, `auto_vacuum != 2`
branch, `Logger::shutdown` sink ownership) are listed there with reasons.

Two review claims did not reproduce and are recorded as such rather than "fixed":

- `INSERT OR IGNORE` does **not** swallow SQLite foreign-key violations; `TagRepository::attach`
  still moved to `ON CONFLICT DO NOTHING` because it is the clearer statement, but no bug
  existed.
- `00-scaffold-reference.md`'s `(24 L)` is a line count, not a path count, so there was no
  count mismatch.

Contract changes that came out of the fixes, all reflected in the pinned spec:

- `02 §4.1`: delta signals and stats are emitted before the future completes.
- `01 §2`: `tide_platform_iface` is `STATIC` (compiles the `Q_OBJECT` bridge headers for MOC).
- `StorageEngine::postAfter` returns `bool`; a refused post must resolve, never hang.
- `TIDE_LOG_DIR` overrides the log directory; `--smoke` writes no log file.

Validation after remediation: `ctest --preset conan-debug` 31/31, `ctest --preset conan-tsan`
31/31 (no reports), 0 warnings, bundle gate OK, `run_smoke` OK, pin 12/12,
`449ccb0b30fc30169d4563a29023215e00200bae010848ef5a0d942104d343c8`.

## D-017 — Follow-up review remediation, phase 1 · accepted 2026-12-13

The second review's corrections are applied; the item list and per-item evidence live in
[`REVIEW_2026-12-13-disposition.md`](REVIEW_2026-12-13-disposition.md) under "Follow-up review".

Decisions that outlive the fixes:

- **Cross-thread notification payloads do not travel inside Qt objects.** QtCore is not built
  with ThreadSanitizer, so a value copied into a `QCallableObject` on one thread and read on the
  other has no happens-before edge TSan can see. Results are published through
  `BackupSharedState` under its `std::mutex`, and the queued call carries only a method name.
  Every later service that signals across threads follows the same shape.
- **Publishing a snapshot is one `rename(2)`.** `QFile::rename` refuses an existing destination,
  and a remove-then-rename sequence can lose both files. Directory and file fsync still follow.
- **State fields shared by the storage thread and a caller thread are read and written under the
  state mutex**, including the sqlite handles released at the end of an attempt.
- **The Gui-free link audit forbids `tide_platform_mac`** as well as the Qt modules and
  frameworks, and unwraps `$<LINK_ONLY:...>` before matching framework flags.
- **`StorageEngine::addCancelHook()` accepts hooks before `start()`** and installs them when the
  thread exists, so a service constructed first cannot lose its shutdown hook.

Validation at acceptance: `ctest --preset conan-debug` 32/32, `ctest --preset conan-tsan` 32/32
with zero ThreadSanitizer reports, 0 warnings, bundle gate OK, `run_smoke` OK, schema PASS,
pin 12/12. The five test-bearing fixes were falsified by reverting them and watching their test
fail; the TSan repair is evidenced by the run that aborted before it (30/32, 9 warnings) and the
run that is clean after (32/32, 0 warnings).

## D-018 — Homebrew Qt is the single Qt source; C++17 baseline · accepted 2026-12-21 (user)

The user asked to keep one Qt install, managed through Homebrew, and the C++20 → C++17 default
from the 2026-12-15 `cpp17-default` pass is folded into the pinned docs at the same time.

- `CMakePresets.json` sets `TIDE_QT_PREFIX=/opt/homebrew/opt/qt` (Homebrew `qt 6.12.1`);
  `cmake/TideQtPrefix.cmake` rejects any `Qt6Core_DIR` that resolves outside that prefix
  instead of rejecting Homebrew. `scripts/probe_link.sh` uses the same default.
- `scripts/normalize_bundle_qt.sh` runs inside `tide_bundle` after `macdeployqt`: it rewrites
  the framework install names macdeployqt leaves pointing at `/opt/homebrew/...` and removes
  plugins whose optional Qt modules (QtPdf, QtSvg, QtVirtualKeyboard) were not deployed.
  `verify_bundle.sh` still fails on any `/opt/homebrew` path inside `Tide.app`.
- `docs/` (C++17 wording + `01 §3.2`), `phases/source/` and `SHA256SUMS` are synchronized;
  `phases/source/SHA256SUMS` sha256 =
  `e66b20ed73819b75f12454a6ab7ed2b6a87d7dbf96c98deb1ca05f80ffff9faf` (12/12 OK).
- `~/Qt/6.12.1/macos` (aqtinstall tree) is no longer referenced by the build and can be
  deleted; Homebrew `qt 6.12.1` at `/opt/homebrew/opt/qt` is the only Qt required.

Evidence (2026-12-21, fresh `build/Debug` + `conan install`): `cmake --preset conan-debug`
exit 0; `cmake --build --preset conan-debug` exit 0; `ctest --preset conan-debug` 32/32;
`tide_bundle` + `verify_bundle.sh` OK; bundle `--smoke` prints
`{"smoke":"ok","schema_version":"1",...}`; `scripts/probe_link.sh` prints
`qt=6.12.1 sqlite=3.55.0 libxml2=2.15.4 spdlog=1.17.0 fts5=1`.

## D-019 — Tide follows Feeder's functions and layout; paid features are included · accepted 2026-12-25 (user)

The user stated that Tide replaces the paid app Feeder, should match its functions and UI/UX, and
should also include what Feeder sells through its upgrade screen.

- `docs/design/09-feeder-parity-and-ui-reference.md` is the layout reference. It amends `05 §1`: an
  icon rail plus a drill-down list replaces the permanent source-list sidebar. Models, delegates,
  undo, accessibility and performance rules of `05` stay.
- New tasks: T5.8 (CSV export, search alerts), T7.9 (email and Telegram targets), T7.10 (iCalendar
  adapter), T7.11 (AI rule condition, suggested selectors), T7.12 (local MCP server). T7.6 also
  writes JSON Feed and an embeddable page.
- Schema v1 and `docs/schema.sql` are unchanged. `002_feeder_parity.sql` widens the outbox kinds
  and adds `saved_search.notify` and `publish_target.json_feed`. `--smoke` now applies every
  compiled-in migration and reports version 2. Calendar feeds are recognised by their content, so
  `feed.source_kind` needs no new value.
- Tide keeps its own name, icons and artwork.

## D-020 — ThreadSanitizer and `QFuture::then` · accepted 2026-12-25

Homebrew's QtCore is not instrumented, so TSan cannot see the mutex inside `QFuture`. From phase 2
on, services chain continuations, and TSan reports the hand-over of every continuation from the
thread that calls `then()` to the thread that finishes the future.

- `tests/tsan.supp` has one rule, `race:QFuture<*>::then<`. It matches the storing side only. The
  `conan-tsan` test preset applies it.
- A small program with a deliberate race between a continuation's body and another thread is still
  reported with the rule active, so the rule does not hide races in our own code.
- Rejected: building an instrumented Qt (hours on this machine, and a second Qt to maintain), and
  suppressing `libQtCore` as a whole, which would hide real races.
- D-017 stands: payloads between our own threads still travel in mutex-guarded state.

## D-021 — Minimum macOS target (`15.0`) and distribution signing blocker · accepted 2026-12-25

- `CMakeLists.txt` (`CMAKE_OSX_DEPLOYMENT_TARGET "15.0"`) and `cmake/Info.plist.in`
  (`LSMinimumSystemVersion`) are pinned to **macOS 15.0** because Homebrew Qt 6.12.1 bottles
  (adopted in D-018, commit `669fea6`) require macOS 15.0 or newer. Keep `conan/macos.profile`
  in sync.
- **External release blocker (unsigned build):** this environment has no Apple Developer ID
  Application certificate or notarization credentials (`notarytool`). `tide_bundle` therefore
  produces an **ad-hoc signed** `Tide.app` suitable for local testing and `verify_bundle.sh`,
  but not for Gatekeeper distribution or notarized `.dmg` release. Full signing/notarization
  remains an external step once Developer ID credentials are supplied.

## D-022 — A migration is never edited once a database has applied it · accepted 2026-12-25

`003_perf_indexes.sql` was edited after it had run on a database, which was then recorded as
version 3 without `idx_article_page_cover`. The list queries name that index with `INDEXED BY`,
so no posts loaded. `004_repair_perf_indexes.sql` repairs such databases. Any schema change,
indexes included, goes in a new numbered file.

## D-023 — Relevance is ranked among the newest 5,000 matches · accepted 2026-12-25

`bm25()` costs the same for every match, so a word found in most of a large library cannot be
ranked within the 30 ms budget (`architecture.md §6`). Sorting by relevance therefore judges the
newest 5,000 posts that match and pass the filters (`storage::kRankedMatches`), which is still
2.5 times the 2,000 results relevance paging can reach (`02 §5.3`). A search with fewer matches
is unaffected, and sorting by date is never cut short. **What this gives up:** for a very common
word, an old post that would have ranked first is not listed by relevance.

Measured on the 100,000-article library the budget names (500 feeds, Apple M2): warm queries
fell from 42–51 ms to 9–32 ms for the broad ones, and p95 over 50 queries from 71.9 ms to
56.8–62.2 ms. **The budget is still missed**: p95 is set by the first pass, run with SQLite's
page cache empty (35–100 ms per query), and "market update" and "design is:unread" stay near
30 ms when warm. The generator draws from ten topic words, so five of the ten queries match
most of the library; a real one is likely to be more selective, but that has not been measured.

**2026-12-26:** the ranked search now walks the index once, not twice, with the same rows in the
same order. With the data cached p95 is 21.9 ms on 100,000 posts, inside the budget, and 39 ms on
200,000; straight after generating the data it reads 39.7 and 53.8 ms.

## D-026 — Search ranks with Tide's own `tide_rank`, ordered as bm25 · accepted 2026-12-26

`bm25()` counts every match of each term to weigh how rare it is. With one term or phrase that
weight is the same for every row, so it cannot change the order, yet on 200,000 posts the count
cost about 15 ms for a common phrase. `storage/search_rank.cpp` follows SQLite's `bm25()` and
takes the weight as 1 in that case; with two or more phrases the value is bm25's own
(`search_query_fts` compares both). Every connection registers it when opened, so the query does
not run in a plain `sqlite3` shell. p95 at 200,000 posts: 39 to 35 ms.

## D-024 — The sync password is kept, in the Keychain only · accepted 2026-12-25

Task T7.8 asks for "Sync now" and a fresh sign-in after a 401. Both need the password, which was
not kept before. It is now stored in the macOS Keychain (`sync.password`), never in SQLite,
settings files or logs, and removed on disconnect. Sync accepts `http://` only for loopback
addresses; everything else must be `https://`.

## D-025 — TSan rules may name the payload types Qt hands across threads · accepted 2026-12-25

Extends D-020. A result struct built on the storage or a pool thread and read on another is ordered
by a lock inside QtCore, which TSan cannot see. `tests/tsan.supp` names those types' own special
members (and a few single hand-over functions), each added after reading its report. **Cost:** a
real race on one of those members would be hidden, and every new cross-thread result type will
need a line. A suite-wide report after adding one is read, not suppressed by default.

## D-027 — Owner's answers on two targets and the M1 gate · accepted 2026-12-26

In the owner's words: "Accept all three: count 100,000 posts, the middle memory run, and pass the
unsigned milestone."

- The 30 ms search budget applies to 100,000 posts (`architecture.md §6`). 200,000 is still
  measured and reported; `08 §5` is pinned and left as written.
- T2.1's 20 MB limit holds if the middle of three runs holds it.
- An ad-hoc signed build passes M1's bundle gate until there is a Developer ID. This changes
  nothing for release: T8.4 still needs signing and notarization.

## D-028 — A silent HTTP/2 request is retried over HTTP/1.1 · accepted 2026-12-26

Two feeds in the owner's export never answered: their IPv6 address is dead from the owner's
network, and Qt 6.12 does not fall back to IPv4 on an HTTP/2 connection, while over HTTP/1.1 it
does. A GET offered HTTP/2 that times out with nothing received is retried once without it,
redirects included, and the host that then answers keeps to HTTP/1.1 until Tide quits. **Cost:**
about 15 s more on the first fetch from such a host, and a server that is simply down is tried
twice within the same 30 s deadline.
