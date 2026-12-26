# Open Questions

Status legend: `blocking` (plan cannot be approved), `precheck` (a bounded phase-0
investigation answers it), `resolved` (answered, kept for the record).

## Blocking

None.

## Precheck-deferred (phase 0 answers these)

| # | Question | Why it matters | Default if unanswered | Owner |
|---|---|---|---|---|
| PQ-1 | Does `macdeployqt` from the official Qt produce a relaunchable bundle when the five Conan libraries are static? | Decides whether phase 8 notarization needs a custom `install_name_tool` pass; affects T0.4 and T8.4 | **Resolved:** T0.4's `tide_bundle` + `verify_bundle.sh` prove a relaunchable bundle | T0.4 |
| PQ-2 | Is Developer ID + hardened runtime (unsandboxed) acceptable for v1 distribution? | Unsandboxed is required for `PublishService` writing to arbitrary `output_dir` without security-scoped bookmarks (`07 §6`) and for `.opml` opens outside the container (`01 §7`) | **Resolved:** unsandboxed Developer ID, recorded as ADR-008 | T0.1 |
| PQ-3 | Initial poll default 30 min and retention 500/feed — keep? | Two settings define the first-run experience and the pruning tests | Keep design defaults (`05 §7.2`) | T1.6 |
| PQ-4 | `feed.position` for per-folder ordering, or alphabetical? | Schema must be frozen before `001_init.sql`; adding later needs migration 002 | **Resolved:** `feed.position` added (D-009.4) and mirrored into `02 §1.1` | T0.3 |
| PQ-5 | Vietnamese UI strings now (`tr()`) or English-only? | Retrofitting i18n across phases of widgets is expensive | Wrap user-facing strings in `tr()` from T4.1; ship English catalogue | T4.1 |
| PQ-6 | Should `rule.scope_folder_id` deletion cascade (silent rule loss) or block folder deletion while rules exist? | `CASCADE` is the only option satisfying the scope `CHECK`; UX must warn | Warn in the delete dialog with the rule count (D-009.5) | T5.1 |

## Resolved

| # | Question | Resolution | Date |
|---|---|---|---|
| RQ-1 | Qt from Conan vs official installer vs Homebrew | Official installer; Conan keeps `sqlite3`, `libxml2`, `lexbor`, `spdlog`, `catch2` (D-002) | 2026-12-13 |
| RQ-2 | Reuse the 1,553-line prototype? | No — reference only (D-003) | 2026-12-13 |
| RQ-3 | Fuzzing toolchain (Apple Clang 16 CLT lacks `libFuzzer`) | Homebrew LLVM via dedicated `fuzz` CMake preset (D-011) | 2026-12-13 |
| RQ-4 | Rule regex engine (`QRegularExpression` vs `re2`) | Keep `QRegularExpression` + PCRE2 `MATCH_LIMIT` + 25 ms watchdog + fixed `"a"*26+"!"` test (D-007) | 2026-12-13 |
| RQ-5 | Apply `plan_revision: 2` task splits and audit fixes? | Yes — all fixes applied across phases 0–8 (D-012) | 2026-12-13 |
| RQ-6 | Is the 30 ms search budget for 100,000 or 200,000 posts? | 100,000 (D-027) | 2026-12-26 |
| RQ-7 | Is the 20 MB download memory limit met if it holds for the middle of three runs? | Yes (D-027) | 2026-12-26 |
| RQ-8 | Does an ad-hoc signed build pass the M1 gate until there is a Developer ID? | Yes (D-027) | 2026-12-26 |

## Drift log

| When | Commit / change | Spec sections touched | Plan impact |
|---|---|---|---|
| 2026-12-13 | `plan_revision: 1` created from uncommitted `docs/` tree | all | baseline pin, `source/SHA256SUMS` |
| 2026-12-13 | `plan_revision: 2` post-audit hardening across phases 0–8 | `D-007`, `D-009.2`, `D-010`, `D-011`, `D-012` (applied in T0.1/T0.3) | split `T4.5`/`T5.6`/`T6.6`/`T7.4`; restored `power_bridge.mm`/`keychain_bridge.mm`/dialogs/repos; fixed lanes, `sync_dirty`, `EXPLAIN`, FTS5 negation, LLVM fuzzing, DMG notarization |
| 2026-12-21 | D-018: Homebrew Qt + C++17 baseline | `01 §3.2`, `architecture.md` ADR-007, `feature-scope.md`, `design/README.md` (C++17 wording) | single Qt source (`/opt/homebrew/opt/qt`); `phases/source` re-pinned (`e66b20ed…`) |
| 2026-12-25 | T8.2 200k-article profiling & additive migration 003 (covering indexes) | `003_perf_indexes.sql`, `architecture.md §6` (budgets unchanged), `phases/task-memory/T8.2.md` | **9/10 budgets met** on unmodified 500-feed / 200,000-article 3.6 GiB DB (`All` `8.72 ms`, `Unread` `0.36 ms`, `Feed` `2.92 ms`, `Folder` `1.26 ms`, `scroll 10k` `42.82 ms`, `ingest 1000` `1,683.83 ms`, `open` `3.81 ms`, `extraction` `0.17 ms`, `RSS` `134.34 MB`). **1/10 remains missed:** `full-text search, 50 queries, p95` = `157.62 ms` (down 78× from `12,301.39 ms`). Root cause: `tests/bench/generator.cpp` draws uniformly from only 10 `kTopics` words at 1/40 probability across ~1,300 words/article, so 5 of 10 queries match 72–83% of the entire corpus (`145k–167k` hits); pure FTS5 `bm25()` alone takes `71–105 ms` warm even after `optimize` (vs `5.5 ms` pure / `12.5 ms` full on 5.5%-selectivity `"tarino"`). Also note `quoteFtsTerm()`/`toFtsMatch()` quote `secur*` and `keno OR lumver` as literals (`0` hits each) — parser semantics left unchanged pending explicit decision. |
