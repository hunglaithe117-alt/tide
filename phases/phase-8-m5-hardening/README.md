---
phase: 8
name: m5-hardening
domain: devops
depth: L3
status: plan_pending_review
depends_on: [phase-7-m4-sources-output]
plan_review: pending
plan_revision_approved: null
approved_by: null
approved_at: null
exit_criteria_met: false
---

# Phase 8 — M5 hardening and release

## Goal

Make it shippable: fuzzers on the two hostile-input surfaces, the full 200k-article benchmark,
an accessibility pass, a signed and notarized bundle that launches on a clean account, and a
real Feeder OPML migration dry-run.

## Why it exists

Everything before this proves the app works for its author. This phase proves it works for a
stranger on a fresh machine — the only segment of evidence that has not been gathered yet.

## Tasks

| # | Task | Blocking | Est. |
|---|---|---|---|
| T8.1 | [Homebrew-LLVM fuzz harnesses + ASan/TSan full-suite run](tasks/T8.1-fuzzing.md) | YES | 8 h |
| T8.2 | [Full 200k Release benchmark and budget sign-off](tasks/T8.2-full-benchmark.md) | YES | 6 h |
| T8.3 | [Accessibility, contrast, reduced-motion, VoiceOver pass](tasks/T8.3-accessibility.md) | YES | 8 h |
| T8.4 | [Signing, `.app` + `.dmg` notarization, clean-account launch](tasks/T8.4-signing-and-notarization.md) | YES | 8 h |
| T8.5 | [Feeder migration dry-run and release checklist](tasks/T8.5-migration-dry-run-and-checklist.md) | YES | 6 h |

## Exit criteria (`08 §7` M5)

- [ ] `fuzz_feed_parser`, `fuzz_html_sanitizer`, `fuzz_opml_import`, `fuzz_search_query` each run
      ≥ 10 min under ASan/UBSan with zero crashes and no input slower than 1 s.
- [ ] `tide_bench` passes every `architecture.md` §6 budget at 500 feeds / 200 000 articles, with
      the JSON artifact attached.
- [ ] VoiceOver walkthrough completes keyboard-only: navigate sidebar, open article, mark read,
      star, search, add feed.
- [ ] `codesign --verify --deep --strict` passes, `notarytool` accepted, `stapler` validated, and
      the app launches on a clean macOS 13+ account with no `/opt/homebrew` or `/Users/` paths in
      `otool -L` output.
- [ ] A real Feeder OPML export imports with zero loss and the first 20 feeds fetch successfully.

## Lanes

- Parallel: `T8.1 ∥ T8.3` after `T7.8` (disjoint: `tests/fuzz/`, `scripts/` vs `src/ui/`).
- Serial after BOTH `T8.1` and `T8.3`: `T8.2` (so parser/sanitizer fuzz fixes are benchmarked
  on `conan-release`) → `T8.4` → `T8.5`.

## Verification budget

| Claim | Check | Cap |
|---|---|---|
| Parser/sanitizer survive fuzzing | 4 harnesses × 10 min, ASan+UBSan, zero crashes | 2 h |
| Every budget still holds | `scripts/run_bench.sh --feeds 500 --articles 200000` | 1.5 h |
| Accessibility | `[manual]` VoiceOver script + `AccessibleTextRole` coverage test | 2 h |
| Distribution | `verify_bundle.sh`, `codesign --verify`, `spctl -a -vv`, clean-account launch `[manual]` | 2 h |
| Migration | `[manual]` Feeder export → import → 20 feeds fetched | 1 h |

## Rollout / rollback

This is the release. Rollback for a bad build is "withdraw the notarized `.dmg` and re-sign
the previous commit"; the app has no auto-update. `MigrationRunner` (`02 §3.2`) enforces
`schema_version <= kMaxSupportedSchemaVersion` so downgrading to an older binary after a
future schema bump refuses safely rather than corrupting `tide.db`.

## Risks

- **Notarization rejects an unsigned embedded dylib** from the Conan static libs (unlikely) or a
  missing hardened-runtime exception. Mitigation: T0.4's bundle gate runs from phase 0 and this
  task only re-runs it.
- **Fuzzing finds a parser bug late.** Mitigation: harnesses were planned in phase 3's corpus
  design and can be added earlier if a phase gate wants them.

## Human review

Release gate: all five exit criteria with evidence, plus a deliberate decision that M1–M4 scope
is what ships. Anything cut gets an entry in `OPEN_QUESTIONS.md` with the phase it deferred to.
