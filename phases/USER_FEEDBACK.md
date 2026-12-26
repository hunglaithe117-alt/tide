# User Feedback — append-only

## 2026-12-13 — design review + plan intake

**Prompt:** "Review for me basic design and detail design in @docs/ for me to generate plan
for this app."

**Delivered:** review of `docs/architecture.md`, `docs/feature-scope.md`,
`docs/schema.sql` and `docs/design/01–08` (2,204 lines), plus a proposed 9-phase shape.

**Answers given to the blocking questions:**

| # | Question | Answer |
|---|---|---|
| BQ-1 | How far should the plan go in this pass? | "All 9 phases in full task detail" |
| BQ-2 | What should happen to the parked `wip/pass-1` prototype? | "Reference only, restart per spec" |
| BQ-3 | How should ADR-007 be closed? | "Official Qt Online Installer" |

**Review findings accepted into the plan** (see [DECISIONS.md](DECISIONS.md) D-004…D-010):

- `tide_services` is forbidden `Qt6::Gui` yet `ImageCache`/`FaviconService` need `QImage`.
- Qt sourcing was still open; Conan Qt is not buildable here (CLT only, clang 16).
- `feature-scope.md` M1 is a quarter of the product, not a vertical slice.
- The prototype cannot be a base (monolithic target, `QTextDocument` sanitizer).
- `QRegularExpression` has no match-timeout API, so `07 §1.2`'s ReDoS defense is fiction.
- Chunked backup blocks vacuum, WAL checkpoint and shutdown's `TRUNCATE`.
- Missing `UNIQUE(article_id, url)` on `enclosure`; re-ingest duplicates rows.
- `sync_dirty` cannot express an offline unsubscribe.
- `idx_article_starred` is not filtered on `is_hidden`.
- No `feed.position`; per-folder ordering is unstorable.
- Folder delete silently cascades rules.
- IMAP has no home in the HTTP-only I/O model.
- Sandbox/entitlements are decided nowhere, yet notarization and `output_dir` depend on it.
- `--smoke` is a gate with no definition.

**Evidence gathered in this session (kept for T0.1–T0.4):**

- `xcode-select -p` → `/Library/Developer/CommandLineTools`; `Apple clang 16.0.0`; no full Xcode.
- ConanCenter has `sqlite3/3.55.0`, `libxml2/2.15.4`, `lexbor/3.0.0`, `spdlog/1.17.0`, `catch2/3.16.1`, `qt/6.12.1`.
- Homebrew `qt 6.12.1` present; a C++20 probe (`QApplication`+`QLabel`+`QNetworkAccessManager`)
  built, linked and ran with clang 16 — so Qt-ABI friction is not a project risk, but the
  chosen toolchain is the official installer.
- Conan 2.35.0, CMake 4.5.0.

**Still required before implementation:** plan approval (`plan_review: approved` naming
`plan_revision: 1`). No phase is open.


## 2026-12-13 — `plan_revision: 1` engineering audit → `plan_revision: 2`

**Prompt:** "review for me phases plan in @[phases] for me I extract from design check for me. If need to update and improve anything ?"

**Audit findings accepted into `plan_revision: 2`** (see `DECISIONS.md` D-007, D-009.2, D-010, D-011, D-012):
- Restored missing `power_bridge.mm` and `keychain_bridge.mm` implementations in dedicated `T5.6a` (removed orphaned `IUrlSchemeBridge` stub).
- Fixed `T0.3` `sync_dirty` schema (nullable `article_id` + `target_url`/`payload_json` + `CHECK`) and added `sync_dirty` write hooks + pull-loop suppression in `T7.8`.
- Wired `SourceRegistry` into `FetchScheduler`/`IngestPipeline` in `T7.1`, added `updatedSourceConfigJson` to `SourceFetchResult`, and removed storage/sanitization from `T7.4b`.
- Moved live `SettingsStore` into `T1.5` so Phase 4 can consume it; moved pure `staggerNextFetch`, `kMaxFolderDepth = 32`, and `SettingsSchema` into `tide_core` (`T1.2`) and `extractDiscoveryLinks` into `tide_core` (`T3.3`) so Phase 2 ∥ Phase 3 is genuinely disjoint.
- Switched `T8.1` fuzzing to Homebrew LLVM (`fuzz` preset, D-011) after verifying Apple Clang 16 CLT lacks `libclang_rt.fuzzer_osx.a`.
- Kept `QRegularExpression` + PCRE2 `MATCH_LIMIT` + 25 ms watchdog (`D-007`) and fixed `T6.1` ReDoS test payload to `"a"*26 + "!"`.
- Split oversized tasks: `T4.5 → T4.5a/b`, `T5.6 → T5.6a/b/c`, `T6.6 → T6.6a/b`, `T7.4 → T7.4a/b`.
- Restored missing UI/compliance surfaces: `FeedDiagnosticsDialog`, `FeedSettingsDialog`, `About → Third-Party Licenses`, `icon_decoder_qt` + `FaviconService` wiring, Finder `.opml` open, missing keyboard shortcuts + fixed focus rule, and `--import-opml --smoke-import` CLI flags (`T4.5a`).
- Fixed verification hygiene: `EXPLAIN QUERY PLAN` allowing `SCAN article USING INDEX`, FTS5 pure-negation handling (`T3.6`), quiet-hours assertion (`T5.6b`), global `QT_QPA_PLATFORM=offscreen` in CMake (`T1.1`), `tide_bundle` `macdeployqt` + `Contents/PlugIns` scan (`T0.4`), `conan-release` benchmarking (`T5.7`/`T8.2`), `.dmg` signing/notarization (`T8.4`), `T8.3` Qt 6.12 accessibility APIs + `blocking: YES`, and `T1.7` data-dir-hashed `QLocalServer` name in `tide_services`.

**User answers (2026-12-13):**
1. Apply all `plan_revision: 2` updates and task splits → **Yes**
2. Fuzzing toolchain (`T8.1`) → **Homebrew LLVM** (`D-011`)
3. Rule regex ReDoS (`T6.1` / `D-007`) → **Recommended** (`QRegularExpression` + PCRE2 `MATCH_LIMIT` + watchdog + fixed `"a"*26 + "!"` test)

**Still required before implementation:** plan approval (`plan_review: approved` naming `plan_revision: 2`).


## 2026-12-13 — plan approval (`plan_revision: 2`) + Phase 0 opened

**Prompt:** "I approve start phase 0 for me."

**Recorded:**
- `phases/README.md` → `plan_review: approved`, `plan_revision_approved: 2`,
  `approved_by: hunglai`, `approved_at: 2026-12-13`.
- `phase-0-precheck/README.md` → `status: in_progress`, same approval fields.

**Phase 0 opened:** T0.1 → T0.2 → T0.3 → T0.4, with T0.5 (non-blocking) at the end.
Open items carried into execution rather than assumed:

| # | Item | Handling |
|---|---|---|
| 1 | Official Qt 6.12.1 not installed (only Homebrew `qt` 6.12.1) | Fetched with `aqtinstall` from `download.qt.io` into `~/Qt/6.12.1/macos`; the Homebrew guard in `CMakePresets.json` stays a hard failure (T0.2). |
| 2 | Homebrew LLVM absent (`/opt/homebrew/opt/llvm`) | The `fuzz` preset is written per D-011 but `brew install llvm` is recorded as a phase-8 prerequisite; the preset fails with an actionable message until then. |
| 3 | `wip/pass-1` still exists on the branch list | Left parked (no merge, no further commits) unless T0.5 review says otherwise. |


## 2026-12-13 — T0.1 executed: design defects corrected and re-pinned

**Changed (clause-level, per D-010):** `docs/architecture.md` (ADR-007 rewritten with the
Conan-spike alternative kept as rejected; ADR-008 added; `UrlSchemeBridge` removed from the
§4 bridge list; AI moved to the Interactive lane in §5), `docs/design/01` (§2 table drops
`Qt6::Xml`, adds `tide_bench` + the D-004 Gui/decode boundary; §3.3 `trusted_schema`
rationale; §4.1 `CFBundleDocumentTypes`; §4.2 `Contents/PlugIns` scan + `--smoke` contract +
`.dmg` signing), `02` (`hasTags`; §6.3 vacuum→optimize→bounded-backup→rotation with the
120 s cap), `03` (`FetchKind` + downgrade/`allowLocalhost` policy), `05` (§5 explicit read
state incl. duplicates, §7.2 `reading.mark_duplicates_read` + `shortcuts.*`), `06` (§7
`QFileOpenEvent` routing, no bridge), `07` (§1.2 D-007 mitigation + post-`COMMIT`
notifications, §4 `EXAMINE`), `08` (§1 `--smoke` + bundle gates), `feature-scope.md` (line 28
wording).

**Pin re-verified:** `cd phases/source && shasum -a 256 -c SHA256SUMS` → 12/12 `OK`.
`phases/source/SHA256SUMS` sha256 = `a69c6978768ab19c8c7ac7b27e71fddf6bb080ceb8b70f325931e1fe06bff61c`
(T0.3 re-pins again after the `schema.sql` deltas).

**Toolchain evidence for T0.2:** Official Qt 6.12.1 fetched without an account with
`aqtinstall 3.3.0` (`aqt install-qt mac desktop 6.12.1 clang_64 -O ~/Qt`); `qmake -v`
reports `Qt version 6.12.1 in /Users/hunglai/Qt/6.12.1/macos/lib`.


## 2026-12-13 — Phase 0 executed (T0.1–T0.5): precheck evidence

**Toolchain (T0.2).** Official Qt 6.12.1 installed at `~/Qt/6.12.1/macos` via
`aqtinstall 3.3.0` (no Qt account). `conanfile.py` pins `sqlite3/3.55.0` (FTS5 on),
`libxml2/2.15.4`, `lexbor/3.0.0`, `spdlog/1.17.0`, `catch2/3.16.1` (test-requires);
`conan.lock` committed. Presets: `conan-debug`, `conan-release`, `conan-asan`, `conan-tsan`,
`fuzz` (Homebrew LLVM — **not installed yet**, `brew install llvm` is a phase-8 prerequisite).
Probe output: `qt=6.12.1 sqlite=3.55.0 libxml2=2.15.4 spdlog=1.17.0 fts5=1` (exit 0).
Forcing `-DTIDE_QT_PREFIX=/opt/homebrew/opt/qt` fails configuration with a named Homebrew
error, as required.

**Schema (T0.3).** D-009 applied to `docs/schema.sql` and copied verbatim into
`resources/migrations/001_init.sql` (9-line header). `scripts/verify_schema.sh` passes 9
checks: auto_vacuum=2, schema_version=1, both integrity checks, duplicate-enclosure rejection
(2 rows before the fix → UNIQUE violation after), `sync_dirty` shape rules, cascade keeping
the queued unsubscribe.

**Bundle + smoke (T0.4).** `tide_bundle` runs `macdeployqt` → `strip_build_rpaths.sh` →
ad-hoc `codesign`; `verify_bundle.sh` reports `OK` (no `/Users/`, `/opt/homebrew/`,
`.conan2/`, `/build/` dependency or LC_RPATH; `libqcocoa` + TLS backend present) and exits
`1` on a bundle with a re-added Homebrew rpath. `Tide.app/Contents/MacOS/Tide --smoke` prints
`{"smoke":"ok","schema_version":"1","db":"…"}` and exits 0, also on a second run.

**Deviation recorded:** the in-bundle executable is `Contents/MacOS/Tide`, not
`Contents/MacOS/tide_app` — CMake 4.5 names the executable after `OUTPUT_NAME` and has no
`MACOSX_BUNDLE_EXECUTABLE_NAME` property. The CMake target stays `tide_app`; five plan/spec
references updated.

**Scaffold (T0.5).** `docs/design/00-scaffold-reference.md` classifies all 26 paths on
`wip/pass-1` (commit `d9d5c6f`); branch parked, no merge.

**Pin:** `phases/source/SHA256SUMS` sha256 =
`87f32c9a98daf42a7af97e7e5085a2f14b30426c58116a8d90d703a1136ccc60` (12/12 `OK`).

**Gate questions for the human:** (1) accept the recorded version tuple and the hard Homebrew
guard; (2) accept the `--smoke` JSON contract as the per-commit gate; (3) keep `wip/pass-1`
parked or delete it; (4) does phase 0 gate open phase 1?

**2026-12-13 — Phase 0 gate held pending editor check.** The user reported VS Code
IntelliSense/CMake errors on `src/app/main.cpp` and `CMakeLists.txt`. Root cause was stale
editor configuration from the pre-plan scaffold, not the toolchain: `clangd`/cpptools pointed
at `build/Release` (no `compile_commands.json`), `cmake.buildDirectory` overrode the presets,
and a leftover `build/CMakeCache.txt` made CMake Tools configure without the Conan toolchain
and `TIDE_QT_PREFIX`. `.vscode/settings.json`, `tasks.json` and `launch.json` were rewritten
around the `conan-debug` preset; `clangd --check src/app/main.cpp` reports 0 errors.
Scaffold branch fate: **keep `wip/pass-1` parked** (user answer).

## 2026-12-13 — Gate 0 → 1: APPROVED

**Reviewer:** hunglai. **Decision:** phase 0 accepted, phase 1 opened.

Approval statement (verbatim): *"yes start approve phase 0 start phase 1 for me"*.

Recorded with the gate:

1. The eight phase-0 exit criteria in `phase-0-precheck/README.md` are all `[x]` with
   command evidence; `exit_criteria_met: true`.
2. The `--smoke` JSON contract (`{"smoke":"ok","schema_version":"1","db":"…"}`, exit 0) is
   the per-commit startup gate.
3. The toolchain tuple `qt=6.12.1 sqlite=3.55.0 libxml2=2.15.4 spdlog=1.17.0 fts5=1` is the
   recorded baseline, with the hard failure on a Homebrew Qt prefix.
4. `wip/pass-1` stays parked (no merge, no further commits).

Phase 1's task breakdown (T1.1–T1.7) is opened under this approval of `plan_revision: 2`.
There was no separate line-by-line review of the phase-1 task list; if any task must change,
the change is recorded here before it is executed.

Next: T1.1 — target graph, platform interfaces, purity gate.

## 2026-12-13 — Phase 1 executed (T1.1–T1.7): awaiting the gate

**State.** All seven tasks `done`; `phases/phase-1-foundation/README.md` is
`status: awaiting_review`, `exit_criteria_met: true`, every criterion ticked with the test that
proves it.

**Validation on the settled tree**

```
cmake --build --preset conan-debug        exit 0, 0 warnings
ctest --preset conan-debug                28/28
ctest --preset conan-tsan                 28/28, zero ThreadSanitizer reports
tide_bundle + verify_bundle.sh            OK
Tide.app/Contents/MacOS/Tide --smoke ×2   exit 0, one JSON line on stdout, no tide.lock after
pin 12/12 OK (manifest 63d94289…)         verify_schema: PASS   probe: qt=6.12.1 … fts5=1
```

**What the phase delivered.** Enforced target graph (eleven targets, configure-time link audit
plus two must-fail compiles); the frozen `tide::*` type set with `canonicalUrlKey`,
`articleDuplicateHash`, `redactUrlForLog` and the settings schema; `Database` + span-based
migration runner with per-migration atomicity; the two-lane storage engine with the corrected
shutdown order; seven repositories, the ten verified queries as golden plans, idempotent ingest,
atomic mark-read with chunked undo, a live `SettingsStore`; retention with D-014 counting,
maintenance, bounded backup; logging with redaction, single-instance IPC and the
`NavigationRouter` seam.

**Deviations the gate should confirm** (each is in `DECISIONS.md` D-014/D-015 and the task
memories): FTS5 keeps its own statements so `statementCount()==0` is not a valid pre-close
invariant; `auto_vacuum != 2` on an existing file is fatal; the bridge interfaces live in
`tide::platform`; the engine exposes `storageSignals()` because `signals` is a Qt macro;
`collapseDuplicates` is rejected in SQL until phase 4's model implements it; log level comes from
CLI/env until phase 4; `08 §4` test 8 is nominal until there are workers (phase 2).

**Oracle phase-1 gate (attempt 1):** no code defect; the one blocker was documentation drift,
now folded into `docs/design/02` and the pinned copy. Findings that belong to later work are
recorded in D-015 rather than fixed here.

**Question for the human:** accept the phase-1 gate and open phase 2 (network + scheduler)?

## 2026-12-13 — Gate 1 → 2: APPROVED, phase 2 HELD

**Reviewer:** hunglai. **Decision:** phase 1 accepted; phase 2 approved to open but **held at
the reviewer's request** — do not start T2.1 until the user says go.

Approval statement (verbatim): *"Approve gate, hold Phase 2"*.

Recorded with the gate:

1. All eight phase-1 exit criteria are `[x]` with the test that proves each; test 8 is ticked as
   nominal until workers exist (re-listed in T2.5/T8).
2. Validation: Debug 28/28, `conan-tsan` 28/28 with zero ThreadSanitizer reports, bundle gate
   OK, `--smoke` one JSON line on stdout twice with no leftover `tide.lock`, pin 12/12
   (`63d94289561a127276a85d3ea8caf15193c5880781f4a0019a9e6db49ec5e777`), schema PASS.
3. Deferred debts stay deferred as recorded in D-015: folder depth/cycle guards at T3.5/T5.2,
   golden plan re-capture after phase 2/3 volume, `SettingsStore::set()` restore bug at M2.
4. Phase 2 is `plan_review: pending` and has not been opened; opening it still requires an
   explicit go-ahead.

Next when released: T2.1 — `FetchClient` with the redirect policy, size cap and SSRF guard.

## 2026-12-21 — Single Qt via Homebrew; C++17 docs re-pinned

**Prompt:** "tôi muốn dùng 1 bản qua homebrew qt thôi ngoài ra còn '/Users/hunglai/go' liệu có
bản quản lý với homebrew không ?"

**Recorded (D-018):**
- The project builds against Homebrew `qt 6.12.1` (`/opt/homebrew/opt/qt`). The Homebrew
  rejection guard in `cmake/TideQtPrefix.cmake` became a prefix check; `CMakePresets.json`
  and `scripts/probe_link.sh` default to the Homebrew prefix.
- `tide_bundle` gained `scripts/normalize_bundle_qt.sh` to rewrite framework install names
  macdeployqt leaves at the Homebrew prefix and to drop plugins with unresolved optional Qt
  modules; `verify_bundle.sh` still rejects any `/opt/homebrew` path in the bundle.
- `docs/` and `phases/source/` re-synced for both the C++17 default and D-018; pin 12/12
  (`e66b20ed…`). `~/Qt/6.12.1/macos` is no longer needed and can be removed.

**Validation:** fresh `conan install` + `cmake --preset conan-debug` + build exit 0,
`ctest --preset conan-debug` 32/32, `tide_bundle` + `verify_bundle.sh` OK, bundle `--smoke`
JSON exit 0, `scripts/probe_link.sh` `qt=6.12.1 … fts5=1`.

## 2026-12-25 — Phase 2 released; phases 2–8 opened for continuous execution

**Prompt (verbatim):** "Run for me until finish all phases @phases/ for me follow plan for me Do
follow best practices".

**Recorded:** this is the explicit go-ahead the phase-2 hold was waiting for. It opens phases
2–8 back to back, so each phase's *automated* exit criteria are run and recorded as before, but
the "Human review" questions are answered with the plan's default and listed for later
confirmation. Nothing here claims that a human reviewed a gate, a VoiceOver walkthrough, or a
notarized build.

**Baseline before T2.1:** `ctest --preset conan-debug` 32/32 on the uncommitted working tree.

**Follow-up prompts (same day, Vietnamese):** Tide replaces the paid app Feeder, so its functions
and UI/UX should match it, work may be delegated, and the features behind Feeder's upgrade screen
should be in Tide too. Recorded as D-019.

**2026-12-25 — Deployment floor and signing status recorded (D-021):**
- `LSMinimumSystemVersion` is `15.0` (matching `CMAKE_OSX_DEPLOYMENT_TARGET` and `conan/macos.profile`)
  due to Homebrew Qt 6.12.1 bottle requirements (commit `669fea6`).
- Distribution signing/notarization remains blocked externally on an Apple Developer ID Application
  certificate + `notarytool` credentials; local bundles are ad-hoc signed only.

## 2026-12-25 — Final close-out round (T8.2 completed / T8.4 unsigned / T8.5 dry-run)

- **Code fixes**:
  - `src/services/favicon_service.{h,cpp}` updated to use an owned `QThreadPool` + `alive_` atomic flag + `this`-guarded continuations (matching `FeedFinder`), removing the latent `QThreadPool::globalInstance()` teardown race on `decoder_` / `links_`. Added deterministic teardown test in `tests/integration/test_favicon.cpp`.
  - `src/storage/repositories/query_builder.cpp` refactored `buildSearch()` to defer `snippet(article_fts, ...)` until after `ORDER BY ... LIMIT` via a `hits` CTE (`INDEX 0:=M4`); updated `SearchRelevance` and `SearchDate` golden plans in `tests/integration/test_queries.cpp`.
  - `scripts/normalize_bundle_qt.sh` + `scripts/verify_bundle.sh` fixed and gated 6 unresolved `@rpath/` dylib dependencies (`libbrotlidec`, `libwebp`, `libwebpmux`, `libwebpdemux`) that silently fell back to `/opt/homebrew`.
- **Docs**: `docs/RELEASE.md` updated from `macOS 13 or later` to `macOS 15.0 or later` (D-021) and synced with full `build/Release/bench_200k.json` metrics.
- **Debug sweep**: `cmake --build --preset conan-debug -j 8 && ctest --preset conan-debug --output-on-failure -j 4` → **76/76 passed** (`22.51 s`).
- **TSan check**: `TSAN_OPTIONS="suppressions=$PWD/tests/tsan.supp" ctest --test-dir build/Tsan -R "^(favicon|feed_finder|queries|search_query_fts)$"` → **4/4 passed** (`26.00 s`). Note: `image_cache` failed TSan separately due to `QMetaObject::invokeMethod(..., Qt::QueuedConnection)` hand-over bypassing `tests/tsan.supp`.
- **T8.4 unsigned DMG**: `./scripts/package.sh` exited `0`; `normalize_bundle_qt: rewrote 13 framework id(s), 6 @rpath dep(s), removed 0 plugin(s)`; produced `dist/Tide-0.1.0-unsigned.dmg` (`45M`, SHA-256 `4bb8a1f1eb23ca3f6f4aa897ce13f35103b7001ca68aafd06bb56d892d14971e`), `verify_bundle.sh --allow-unsigned dist/Tide.app` OK (including `@rpath/` check), `Tide --smoke` `{"smoke":"ok","schema_version":"2",...}`, `LSMinimumSystemVersion=15.0`, 6 license texts bundled. Details in `phases/task-memory/T8.4.md`.
- **T8.5 `--smoke-import` dry-runs** (rebuilt Release binary, throwaway `TIDE_DATA_DIR`):
  - `feeder_export.opml`: `{"imported":4,"skipped":0,"failed":0}` (exit `0`).
  - `invalid_urls.opml`: `{"imported":2,"skipped":0,"failed":5,"failed_items":[...]}` (exit `1`, all 5 reasons actionable).
  - `duplicates.opml`: `{"imported":2,"skipped":1,"failed":0}` (exit `0`).
  - `billion_laughs.opml`: `{"imported":0,"skipped":0,"failed":0,"error":"The file declares XML entities, which are not allowed"}` (exit `1`).
  Details in `phases/task-memory/T8.5.md`.
- **T8.2 200k Release benchmark (Apple M2 / 8 GB RAM, macOS 15.8.1, ~3.6 GiB synthetic DB)**: **completed end-to-end (`13m12s`), 3/10 budgets met / 7/10 missed** (`build/Release/bench_200k.json`).
  - Met: `open + feed list + unread counts` `3.59 ms` (budget `100`), `readability extraction` `0.33 ms` (budget `100`), `resident memory` `139.20 MB` (budget `500`).
  - Missed: `page of 200` All `95.52 ms` / Unread `132.55 ms` / Feed `52.69 ms` / Folder `272.11 ms` (budget `50`), `full-text search` `12,301.39 ms` (budget `30`, unblocked from >18 min stall), `scroll simulation` `4,332.49 ms` (budget `500`), `ingest 1000 items (with 5 rules)` `5,163.60 ms` (budget `2,000`).
  Details in `phases/task-memory/T8.2.md`.
- **Remaining manual / external items**:
  1. Real Feeder OPML export migration dry-run (`T8.5` `[manual]`).
  2. Manual VoiceOver walkthrough (`T8.3` `[manual]`).
  3. Apple Developer ID certificate + `notarytool` credentials + clean-account launch test (`T8.4`).
  4. T8.2 performance follow-up for the 7 missed budgets (`phases/task-memory/T8.2.md`).

## 2026-12-25 — Measurements after D-023 (supersedes the T8.2 figures above)

- Full-text search, 500 feeds / 100,000 articles (Apple M2): p95 56.8-62.2 ms against a 30 ms
  budget, still missed (D-023). The 3-of-10 table and the 12,301.39 ms search figure above are
  from before the indexing and ranking changes.
- The 200,000-article run recorded in `phases/task-memory/T8.2.md` (before D-023) met 9 of 10
  budgets; its search p95 was 157.62 ms. No 200,000-article run has been made since D-023.
- The installer remains unsigned.

## 2026-12-26 — M1 gate evidence (T4.6)

Debug `tide_bundle`, `build/Agent-UI/Tide.app`.

```
$ scripts/verify_bundle.sh build/Agent-UI/Tide.app; echo "bundle=$?"
verify_bundle: bundle is ad-hoc signed (Signature=adhoc); Developer ID Application signature required (pass --allow-unsigned for local dev builds)
verify_bundle: FAIL (1 problem(s))
bundle=1

$ scripts/verify_bundle.sh --allow-unsigned build/Agent-UI/Tide.app; echo "bundle=$?"
verify_bundle: note — unsigned/dev mode: bundle is ad-hoc signed (Signature=adhoc, not Developer ID)
verify_bundle: OK
bundle=0

$ env -u QT_PLUGIN_PATH -u DYLD_LIBRARY_PATH TIDE_DATA_DIR=<temporary> .../MacOS/Tide --smoke
{"smoke":"ok","schema_version":"5","db":"<temporary TIDE_DATA_DIR>/tide.db"}
```

Not done: the manual HTTPS check in the bundled app.

**Question for you (M1: ship or continue?)** Is the M1 slice good to ship as an unsigned local
build, or should work continue first? Does `--allow-unsigned` count for the gate until there is a
Developer ID certificate? Unanswered.

## 2026-12-26 — 200,000-article measurements (supersedes the search figures above)

- `run_bench.sh --preset conan-release`, 500 feeds, 200,000 articles: full-text search p95 57.7 ms
  against 30 ms, still missed; the other 9 budgets met. Figures in `phases/task-memory/T8.2.md`.
- Release app off screen on that data, warm disk cache: first list painted in 337-615 ms; 10,000
  rows scrolled at worst 8.5 ms a frame.

## 2026-12-26 — Search made faster; the plan's three remaining behaviours

- Relevance search walks the index once and ranks with `tide_rank` (D-026): p95 18 to 22 ms on
  100,000 posts (budget 30), 35 ms on 200,000 (supersedes the 57.7 ms above).
- A post can be dragged onto a tag; a feed's notification is rewritten to "N new articles"
  instead of alerting again; copies of a story within one feed group once another feed has it.
- Three questions are waiting in `OPEN_QUESTIONS.md` (DQ-1 to DQ-3).

## 2026-12-26 — Your answers, and what they closed

You wrote: "Accept all three: count 100,000 posts, the middle memory run, and pass the unsigned
milestone" (D-027). This answers the M1 question above and DQ-1 to DQ-3.

- Closed: T2.1, T4.6, T5.7, T8.2.
- HTTPS check, done by Claude: the packaged app fetched two public feeds (status 200).
- Search at 100,000 posts: 25 to 30 ms with the file in memory (one run of five at 30.2), 41 to
  63 ms when this Mac had dropped it. Worth re-measuring on a Mac with free memory.
- Still open: T8.4 (Developer ID, notarization, clean account) and T8.5 (a real Feeder export).

## 2026-12-26 — Your Feeder export

- 100 feeds imported into your library, none skipped or failed; 94 have posts. Your export has no
  folders.
- Six do not load: 2ality.com and one Reddit feed (404), another Reddit feed (429, too many
  requests), codeaholicguy.com and neurosciencenews.com (a web page instead of a feed),
  db-engines.com (incomplete certificate chain).
- Fixed on the way: feeds on servers with a dead IPv6 address never loaded (D-028).
- Still open: T8.4 (no signing certificate on this Mac yet) and T8.5 (the run on a signed build).
