---
phase: 6
name: m3-reading-power
domain: web-fe
depth: L3
status: plan_pending_review
depends_on: [phase-5-m2-daily-driver]
plan_review: pending
plan_revision_approved: null
approved_by: null
approved_at: null
exit_criteria_met: false
---

# Phase 6 — M3 reading power and automation

## Goal

Rules and filters with an editor, non-destructive duplicate grouping, asynchronous full-text
extraction for truncated feeds, the in-app Briefing and Dashboard, and unlimited local TTS.

## Why it exists

This is where Tide stops being a reader and becomes a filter: the rules engine decides what
you see, extraction decides how much of it you can read, and the digest decides what you look
at first. It is also the phase with the most cross-subsystem coupling (rules touch ingest,
tags, outbox and notifications), which is why it comes after the daily-driver phase.

## Tasks

| # | Task | Blocking | Est. |
|---|---|---|---|
| T6.1 | [RuleEngine core + match grammar + safety](tasks/T6.1-rule-engine.md) | YES | 10 h |
| T6.2 | [Rule persistence, ingest application, post-commit actions](tasks/T6.2-rule-application.md) | YES | 8 h |
| T6.3 | [Rules editor, live preview, unhide hidden articles](tasks/T6.3-rules-editor.md) | YES | 8 h |
| T6.4 | [ContentExtractor (async post-ingest)](tasks/T6.4-content-extractor.md) | YES | 10 h |
| T6.5 | [DuplicateFilter grouping UI](tasks/T6.5-duplicate-filter.md) | YES | 6 h |
| T6.6a | [Briefing & Local Dashboard views](tasks/T6.6a-briefing-and-dashboard.md) | YES | 8 h |
| T6.6b | [macOS TTS (`speech_bridge.mm`) + `TtsBar`](tasks/T6.6b-tts-bridge-and-bar.md) | YES | 6 h |

## Exit criteria (`08 §7` M3)

- [ ] Rules truth-table green for every field/operator/`all`/`any`/`not`/`stop` combination.
- [ ] A slow-regex rule is reported and never stalls ingest (bounded input + watchdog).
- [ ] Rule actions apply inside the ingest transaction; notifications are emitted only after
      commit.
- [ ] Extraction improves a truncated article, never overwrites `content_html`, and respects
      the quality guard; failures are terminal (no retry loop).
- [ ] Duplicates group within the window without deleting anything.
- [ ] Briefing and Dashboard render from real data; dashboard widgets reorder and persist.
- [ ] TTS speaks multi-paragraph articles with pause/resume/rate and stops on article switch
      `[manual]`.

## Lanes

Serial: `T6.1 → T6.2 → (T6.3 ∥ T6.4) → T6.5 → (T6.6a ∥ T6.6b)`. (`T6.4` and `T6.5` both edit
`article_repository.*`, so `T6.5` follows `T6.4`.) `T6.6a` and `T6.6b` touch disjoint UI and
platform files.

## Verification budget

| Claim | Check | Cap |
|---|---|---|
| Rule semantics are exact | `ctest -R rule_engine` truth table (≥ 60 cases) | 2 h |
| Rules cannot stall ingest | `ctest -R rule_safety` with backtracking payload `"a"*26 + "!"` | 1 h |
| Action atomicity | `ctest -R rule_application`: rollback leaves no tags/outbox rows, no notification | 1.5 h |
| Editor preview matches engine | `ctest -R rules_editor` on 50 fixture articles | 1 h |
| Extraction quality | `ctest -R 'readability|extraction'` corpus: improvement ratio, no regression on full articles | 2 h |
| Duplicate grouping | `ctest -R duplicates` window/edge cases + UI pill test | 1 h |
| Digest/Dashboard/TTS | `ctest -R 'briefing|dashboard|tts'` + `[manual]` TTS checklist | 2 h |

## Rollout / rollback

Rules persist `is_hidden = 1` per article at ingest time; disabling a rule stops hiding
*future* articles, while existing hidden rows are recovered via the "Show Hidden / Unhide"
view/action in `T6.3`. Extraction adds `extracted_html`; disabling it reverts to
`content_html` with no data loss.

## Risks

- **Rules engine becomes a scripting language.** Mitigation: the grammar in `07 §1.2` is
  closed; the editor offers exactly those fields/operators, and an unknown key is rejected at
  save time.
- **Extraction hammering sites.** Mitigation: bounded queue (2 concurrent), per-host limiter
  reuse, `Failed` is terminal, and the auto-trigger threshold is configurable.
- **Notification ordering**: T6.2 is the only place that emits them; `T5.6b`'s service is
  called, not re-implemented.

## Human review

Gate: M3 checklist with the truth-table count, the extraction corpus ratios, and the manual
TTS checklist signed. Also confirm the default `reading.auto_extract_truncated = true`.
