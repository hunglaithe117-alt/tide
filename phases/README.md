---
source_locator: repo:/Volumes/Storage/practice/rss-reader + docs/ (uncommitted working tree)
source_revision: sha256 manifest at phases/source/SHA256SUMS (12 files)
plan_revision: 2
depth: L3
domain: mixed
plan_review: approved
plan_revision_approved: 2
approved_by: hunglai
approved_at: 2026-12-13
---

# Tide — Implementation Plan

Nine phases from an empty build tree to a notarized `.app` and `.dmg`. Every phase is a
reviewable increment with its own exit gate; no phase opens until the previous gate is
recorded in [USER_FEEDBACK.md](USER_FEEDBACK.md).

**Entry rule:** implementation may not start until this file records
`plan_review: approved` with `plan_revision_approved: <current plan_revision>`.

## 1. Pinned source

The design suite was captured verbatim into [`source/`](source/) with sha256 manifest
[`source/SHA256SUMS`](source/SHA256SUMS). All task files cite sections of the **pinned**
copy; a spec edit under `docs/` does not change the plan until the drift protocol (§9) runs.

Re-verify the pin:

```sh
cd phases/source && shasum -a 256 -c SHA256SUMS
```

The parked `wip/pass-1` prototype is reference-only; its per-file verdicts live in
[`docs/design/00-scaffold-reference.md`](../docs/design/00-scaffold-reference.md) (T0.5).

## 2. Depth and domain

- **Domain: mixed.** Phases 0–1 are devops/build/backend, 2–3 backend/core, 4–6 UI/services
  (Qt Widgets + macOS bridges), 7 mixed, 8 devops/release. Each phase declares one owning
  domain; cross-domain interfaces are named deliverables (§6).
- **Depth: L3.** Triggers: persisted user data with irreversible deletes (retention),
  security boundary against hostile feeds (XXE/XSS/SSRF), a single-connection storage
  engine with concurrency contracts, schema freeze, and a signed distributable. L3
  artifacts live in this file (§7 alternatives, §8 pre-mortem), [DECISIONS.md](DECISIONS.md)
  (ADRs), and per-phase `## Rollout / rollback`.

## 3. Phases

| # | Phase | Domain | Depends on | Exit gate (evidence) | Est. |
|---|---|---|---|---|---|
| 0 | [precheck](phase-0-precheck/README.md) | devops | — | Clean configure from pinned `conan.lock` + official Qt (plus `conan-tsan`/`conan-asan`/`fuzz` presets); `001_init.sql` applies and passes FTS5 `integrity-check` + nullable `sync_dirty`; `tide_bundle` + `verify_bundle.sh` (incl. `PlugIns`) proven; ADRs recorded | 0.5–1 d |
| 1 | [foundation](phase-1-foundation/README.md) | backend | 0 | Target DAG enforces purity; `08 §4` storage tests 1–8 green; live `SettingsStore`; redaction tests; data-dir-scoped single-instance IPC | 1–1.5 w |
| 2 | [net-scheduler](phase-2-net-scheduler/README.md) | backend | 1 | `08 §3` all 9 local-server scenarios green; serial internal order `T2.1→T2.4→(T2.5∥T2.6)` | 1–1.5 w |
| 3 | [core-parsing](phase-3-core-parsing/README.md) | backend | 1 | `08 §2` corpus green; XXE/billion-laughs < 50 ms; XSS golden twins; OPML 3-level round-trip; pure-negation FTS5 safe; fuzz seed corpora committed | 1.5–2 w |
| 4 | [m1-ui-slice](phase-4-m1-ui-slice/README.md) | web-fe | 2, 3 | `08 §7` M1 gate: `tide_tests` + `tide_ui_tests` green, `tide_bundle` + `verify_bundle.sh` clean, clean-env `Tide.app --smoke`, OPML import/export UI round-trip | 2–3 w |
| 5 | [m2-daily-driver](phase-5-m2-daily-driver/README.md) | web-fe | 4 | `08 §7` M2 gate + all 5 macOS bridges (`power`, `notification`, `dock_badge`, `login_item`, `keychain`) + `FeedSettings`/`FeedDiagnostics`/`About-Licenses` + `conan-release` `tide_bench` 500-feed budgets | 2.5–3.5 w |
| 6 | [m3-reading-power](phase-6-m3-reading-power/README.md) | web-fe | 5 | `08 §7` M3 gate (rules truth tables + ReDoS watchdog, duplicates, extraction quality, digest/dashboard, `speech_bridge.mm` TTS manual) | 2–3 w |
| 7 | [m4-sources-output](phase-7-m4-sources-output/README.md) | mixed | 6 | `08 §7` M4 gate (`SourceRegistry` wired into scheduler/ingest, 7 adapters, outbox, publish, AI kill-switch UI+service, FreshRSS sync with `sync_dirty` hooks) | 3–4 w |
| 8 | [m5-hardening](phase-8-m5-hardening/README.md) | devops | 7 | `08 §7` M5 gate: Homebrew-LLVM fuzzers clean, ASan/TSan green, `conan-release` 200k bench, blocking VoiceOver pass, notarized `.app` + `.dmg` clean-account launch + HTTPS/Keychain check, Feeder OPML dry-run | 1.5–2 w |

Milestone mapping: phases 1–4 = M1, 5 = M2, 6 = M3, 7 = M4, 8 = M5
(`feature-scope.md` §"Engineering Delivery Milestones").

## 4. Critical path and parallel batches

```
0 ──► 1 ──┬──► 2 ──┐
           └──► 3 ──┴──► 4 ──► 5 ──► 6 ──► 7 ──► 8
```

- **Parallel batch A (phases 2 ∥ 3):** strictly disjoint write scopes:
  - Phase 2 owns `src/net/`, `src/services/fetch_scheduler.*`, `src/services/feed_finder.*`,
    `src/services/favicon_service.*`, `tests/support/local_http_fixture.*`,
    `tests/integration/fixtures/discovery/`, `tests/integration/test_http_*`.
  - Phase 3 owns `src/core/` (parsers, sanitizer, `extractDiscoveryLinks`, reader transform,
    search query), `src/services/opml_service.*`, `tests/corpus/`, `tests/fuzz/corpus/`.
  - Neither consumes an interface the other defines: `staggerNextFetch`, `kMaxFolderDepth`,
    `FeedParser::parse` signature, and `IDiscoveryLinkExtractor` are frozen in phase 1 (T1.2).
- **Everything after phase 4 is serial** across phases because phases 5–7 share `MainWindow`,
  `SidebarModel`, `PreferencesDialog`, `SettingsStore`, and `IngestPipeline`.
- **Within-phase parallelism** is declared per phase in `## Lanes` (verified disjoint `Touches:`).

## 5. Verification policy

- Commands are absolute: configure once per worktree, then targeted `ctest`.
  ```sh
  conan install . -of build -s build_type=Debug --build=missing
  cmake --preset conan-debug && cmake --build --preset conan-debug
  ctest --preset conan-debug --output-on-failure -R <task-regex>
  ```
- **Headless UI tests:** `tests/CMakeLists.txt` (T1.1) sets
  `set_tests_properties(<ui_tests> PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")` so
  every `ctest` run is headless-safe without needing ad-hoc env prefixes.
- **Performance benchmarks:** `tide_bench` MUST run against `conan-release` (`-O2`/`-O3`),
  never Debug (`-O0`).
- **Sanitizers & fuzzing:** T0.2 defines `conan-tsan`, `conan-asan`, and `fuzz` (Homebrew
  LLVM, D-011) presets alongside `conan-debug` and `conan-release`.
- **No automated test touches the internet** (`08` preamble). Manual gates are labelled
  `[manual]`: bundled `Tide.app` HTTPS check (`01 §8`), Keychain round-trip (`06 §8`),
  VoiceOver walkthrough (`05 §8`), Feeder OPML dry-run (`08 §7`), notarized `.dmg` launch
  (`01 §4.2`).
- Evidence is recorded per task in `task-memory/T{N}.{M}.md`. Summaries are not evidence.

## 6. Cross-phase interface contracts (agreed before dispatch)

| Contract | Frozen in | Consumed by | Shape |
|---|---|---|---|
| Domain types & pure helpers (`tide::Feed`, `ArticleListItem` incl. `hasTags`, `ArticleDetail`, `ParsedFeed`, `ParsedItem`, `IngestDelta`, `ArticleQuery`, `KeysetCursor`, `StoragePriority`, `core::staggerNextFetch`, `core::kMaxFolderDepth = 32`) | T1.2 | every later phase | `02 §1`, `04 §1.1`, `02 §5.1` |
| Settings schema & live `SettingsStore` | T1.2 (schema in `tide_core`) + T1.5 (runtime store) | 4–8 | `05 §7.2` table + `reading.mark_duplicates_read` + `shortcuts.*` |
| Storage async contract | T1.4 | 2, 4–8 | `QFuture<T>` from `StorageEngine::submit(priority, fn)`; no `sqlite3*` outside `storage/` |
| Fetch contract (`FetchRequest` incl. `FetchKind`, `FetchResult`, `FetchStatus`) | T2.1 / T2.2 | 4–8 | `03 §1.2` + `FetchKind` (T2.2); `std::shared_ptr<const QByteArray>` handoff |
| Platform bridge interfaces (6 bridges, no orphaned `IUrlSchemeBridge`) | T1.1 (`tide_platform_iface`) | 2, 5–8 | `06` §1–§6 signatures; mockable, no AppKit in `tide_tests` |
| Ingest pipeline & `SourceAdapter` seam | T4.5a / T7.1 | 5–8 | `IngestPipeline::ingest(feedId, ParseResult, FetchMeta, updatedSourceConfigJson) -> QFuture<IngestDelta>`; adapters never write DB or sanitize |

Rule: a phase may add fields to a contract only by editing the pinned spec copy and the
owning task; ad-hoc structs or settings keys across phase boundaries are rejected at review.

## 7. Alternatives considered (L3)

| Decision | Options | Chosen | Why |
|---|---|---|---|
| Stack | C++17/Qt 6; Rust+egui/Tauri; SwiftUI | C++17/Qt 6 | User mandate and design suite target (C++17 default since D-018). |
| Qt sourcing | ConanCenter `qt/6.12.1`; official Qt installer; Homebrew | **Homebrew `qt 6.12.1`** at `/opt/homebrew/opt/qt` (user 2026-12-21, D-018) | Single Qt install managed by Homebrew; Conan stays on the 5 C/C++ libs; `macdeployqt` + `normalize_bundle_qt.sh` bundle the frameworks into `Tide.app`. |
| Rule regex engine | `QRegularExpression` (PCRE2); `re2` via Conan | **`QRegularExpression` + PCRE2 `MATCH_LIMIT` + watchdog** (D-007, user 2026-12-13) | Zero new Conan/Abseil dependency risk on Apple Clang 16; full PCRE2 syntax; PCRE2's compiled `MATCH_LIMIT` aborts pathological backtracking cleanly. |
| Fuzzing toolchain | Apple Clang 16 CLT; Homebrew LLVM; Linux CI only | **Homebrew LLVM (`fuzz` preset)** (D-011, user 2026-12-13) | Apple Clang 16 CLT lacks `libclang_rt.fuzzer_osx.a`; Homebrew LLVM enables local macOS `libFuzzer` + ASan/UBSan. |
| Scaffold | refactor `wip/pass-1`; reference only; delete | **Reference only** (user 2026-12-13) | Monolithic target + banned `QTextDocument` sanitizer. |

## 8. Pre-mortem — what makes this plan wrong

1. **Phase 4/5 UI + bridge integration overruns estimate.** Mitigation: `T4.5`, `T5.6`, `T6.6`,
   and `T7.4` are split into focused single-domain tasks (`T4.5a/b`, `T5.6a/b/c`, `T6.6a/b`,
   `T7.4a/b`) so every task has a narrow `Touches:` set and an independent gate.
2. **Qt 6.12 + clang 16 header/ABI or `macdeployqt` friction.** Mitigation: phase 0 `T0.4`
   adds a `tide_bundle` target running `macdeployqt` and validates `Contents/MacOS`,
   `Contents/Frameworks`, and `Contents/PlugIns` before product code exists.
3. **Storage thread contention surfaces only at scale.** Mitigation: `tide_bench` lands in
   phase 5 (`T5.7`) running on `conan-release` against 200k rows.
4. **Rule regex ReDoS.** Mitigation: `D-007` relies on PCRE2's compiled `MATCH_LIMIT` abort +
   pattern cap ≤ 512 + 32 KB slice + parse-pool 25 ms `ruleSlow` watchdog, verified with the
   genuinely backtracking payload `"a"*26 + "!"` (`T6.1`).
5. **Source adapters rot faster than release cadence.** Mitigation: `ISourceAdapter` wired
   through `FetchScheduler` (`T7.1`) maps `FormatChanged` to a non-disabling diagnostics badge.
6. **Scope pressure skips the gate after phase 4.** Mitigation: phase 4's gate explicitly
   asks whether to continue to M2 or ship M1 first.

## 9. Drift protocol

When `docs/` changes after approval:

1. `git diff --stat -- docs/` and `diff -r docs/design phases/source` to list changed files.
2. Map changed sections to tasks (tasks cite section numbers, not prose).
3. Apply targeted edits, bump `plan_revision`, re-run the plan gate, append a drift table
   to [OPEN_QUESTIONS.md](OPEN_QUESTIONS.md).
4. Never patch code against an unapproved requirement.

## 10. Files in this plan

- [OPEN_QUESTIONS.md](OPEN_QUESTIONS.md) — blocking vs precheck-deferred, with defaults
- [DECISIONS.md](DECISIONS.md) — append-only ADR log for this plan
- [USER_FEEDBACK.md](USER_FEEDBACK.md) — every human review, append-only
- [source/](source/) — pinned design copy + manifest
- [task-memory/](task-memory/) — per-task evidence, created at execution
- `phase-N-*/README.md` + `phase-N-*/tasks/T{N}.{i}-*.md`
