---
phase: 0
name: precheck
domain: devops
depth: L3
status: approved
depends_on: []
plan_review: approved
plan_revision_approved: 2
approved_by: hunglai
approved_at: 2026-12-13
exit_criteria_met: true
---

# Phase 0 — Precheck (build feasibility + frozen constraints)

## Goal

Prove in under a day that the toolchain, the schema and the bundle pipeline work on *this*
machine, and convert the design's dangling decisions into recorded ADRs. This phase writes
no product code. Its job is to fail fast: if the official Qt bundle cannot be produced, or
`001_init.sql` does not apply cleanly, that must surface now rather than in phase 4.

## Why it exists

The design suite had no build gate. `01 §3.2` budgets a two-hour Conan Qt spike that cannot
succeed here (Command Line Tools only, no full Xcode), the sandbox decision is absent
entirely, and `--smoke` is referenced as a gate in three places without a definition. All
four are cheap now and expensive after 10k lines of `src/`.

## Tasks

| # | Task | Domain | Blocking | Est. |
|---|---|---|---|---|
| T0.1 | [Close ADRs, correct spec defects](tasks/T0.1-close-adrs-and-spec-defects.md) | devops | YES | 2 h |
| T0.2 | [Toolchain bootstrap + link probe](tasks/T0.2-toolchain-bootstrap.md) | devops | YES | 3 h |
| T0.3 | [Freeze schema v1](tasks/T0.3-freeze-schema-v1.md) | backend | YES | 1.5 h |
| T0.4 | [Bundle hygiene + `--smoke` contract](tasks/T0.4-bundle-hygiene-and-smoke-contract.md) | devops | YES | 2 h |
| T0.5 | [Scaffold disposition record](tasks/T0.5-scaffold-disposition.md) | devops | NO | 0.5 h |

## Exit criteria

- [x] `DECISIONS.md` D-004…D-010 are `accepted` or explicitly rejected with a note; ADR-007
      and the new distribution ADR are mirrored into `docs/architecture.md` §7.
      (D-005 became `accepted` with plan approval; ADR-007 rewritten, ADR-008 added.)
- [x] `docs/` and `phases/source/` contain the same corrected spec text; `SHA256SUMS` rerun
      and recorded in `USER_FEEDBACK.md` (12/12 `OK`, manifest
      `87f32c9a98daf42a7af97e7e5085a2f14b30426c58116a8d90d703a1136ccc60`).
- [x] `conan install` + `cmake --preset conan-debug` succeed from a clean tree with the
      official Qt prefix, and a probe target proves `sqlite3` FTS5, `libxml2`, `lexbor`,
      `spdlog` and `Qt6::Widgets` all link in one binary.
      (`rm -rf build/Debug` → `conan install --lockfile=conan.lock` → configure → build →
      `tide_bundle` → `bundle_smoke` all green; probe prints
      `qt=6.12.1 sqlite=3.55.0 libxml2=2.15.4 spdlog=1.17.0 fts5=1`.)
- [x] `resources/migrations/001_init.sql` applies inside `BEGIN IMMEDIATE; … COMMIT;`, sets
      `schema_version = 1`, and passes `INSERT INTO article_fts(article_fts) VALUES('integrity-check')`.
      (`scripts/verify_schema.sh` → PASS; pre-fix duplicate enclosure accepted, post-fix rejected.)
- [x] `scripts/verify_bundle.sh` exists, and its negative case (a bundle referencing a
      Homebrew path) exits non-zero.
      (`verify_bundle: OK` on the deployed bundle; `dirty_exit=1` naming
      `/opt/homebrew/opt/qt/lib`.)
- [x] `wip/pass-1` disposition is recorded and the reference snippets are indexed.
      (`docs/design/00-scaffold-reference.md`, 26 paths, branch parked at `d9d5c6f`.)

## Lanes

All five tasks are serial: T0.2 needs T0.1's Qt decision text, T0.3 needs T0.1's schema
deltas, T0.4 needs T0.2's toolchain, T0.5 is independent but too small to schedule
separately.

## Verification budget

| Claim | Check | Cap | Result |
|---|---|---|---|
| The pinned toolchain builds and links every dependency together | `bash scripts/probe_link.sh` (T0.2) exits 0 and prints each library version | 3 h | **pass** — `qt=6.12.1 sqlite=3.55.0 libxml2=2.15.4 spdlog=1.17.0 fts5=1` |
| The schema is executable and FTS5-consistent | `bash scripts/verify_schema.sh` (T0.3) exits 0, both `integrity_check` and FTS `integrity-check` pass | 1.5 h | **pass** — 9 checks, `verify_schema: PASS` |
| The bundle gate detects leaks | `scripts/verify_bundle.sh` on a deliberately dirty bundle exits 1 (T0.4) | 1 h | **pass** — clean `OK`, dirty `1` |
| Decisions are recorded and mirrored | `grep -c 'accepted\|rejected' DECISIONS.md`, `diff` of spec copies | 0.5 h | **pass** — 13 accepted lines, 12 identical spec pairs |

## Rollout / rollback

No runtime change. Rollback = revert the phase-0 commit; nothing else depends on it.

## Risks

- **Official Qt download may be interactive** (Qt account/installer). If it cannot be
  automated, T0.2 falls back to an existing local prefix and records the exact path in
  `CMakePresets.json`; the plan is unaffected.
- **`macdeployqt` may copy Homebrew dylibs** if both Qt installs are visible. T0.4 asserts
  the bundle has no `/opt/homebrew` reference, which is the detector.

## Human review

Gate question: do the five exit criteria hold, and does the recorded toolchain story match
what the machine can actually do? See [USER_FEEDBACK.md](../USER_FEEDBACK.md).
