---
phase: 4
name: m1-ui-slice
domain: web-fe
depth: L3
status: plan_pending_review
depends_on: [phase-2-net-scheduler, phase-3-core-parsing]
plan_review: pending
plan_revision_approved: null
approved_by: null
approved_at: null
exit_criteria_met: false
---

# Phase 4 — M1 vertical slice (usable reader)

## Goal

The first build a person can actually read feeds in: three panes, a virtualized article list,
a sanitized reader, add-feed with autodiscovery, OPML import/export, mark read/star with a
10-second undo, retention, and a bundle that launches. This is `feature-scope.md` M1 — split
out of the single milestone it was originally bundled into.

## Why it exists

It is the first point where models, threads and dialogs meet, and therefore the first honest
integration test of phases 1–3. It is also the natural stopping point: everything after it is
optional depth.

## Tasks

| # | Task | Blocking | Est. |
|---|---|---|---|
| T4.1 | [AppController, MainWindow shell, view states](tasks/T4.1-app-shell-and-view-states.md) | YES | 8 h |
| T4.2 | [SidebarModel (4-section ready) + unread deltas](tasks/T4.2-sidebar-model.md) | YES | 6 h |
| T4.3 | [ArticleListModel + delegate](tasks/T4.3-article-list-model.md) | YES | 8 h |
| T4.4 | [ReaderView + image loading + theme](tasks/T4.4-reader-view.md) | YES | 8 h |
| T4.5a | [IngestPipeline, Favicon trigger, CLI `--import-opml`](tasks/T4.5a-ingest-pipeline-and-cli-import.md) | YES | 6 h |
| T4.5b | [AddFeedDialog, ImportReport, `icon_decoder_qt`, OPML export](tasks/T4.5b-add-feed-opml-and-icons-ui.md) | YES | 6 h |
| T4.6 | [Read/star, undo, retention wiring, M1 bundle gate](tasks/T4.6-read-star-undo-and-m1-gate.md) | YES | 6 h |

## Exit criteria (`08 §7` M1)

- [ ] Launch → restore last view, sidebar with feeds + unread counts, article list from real
      data, article opens in the reader with sanitized HTML and async images.
- [ ] Paste a site URL → discovery offers validated candidates → subscribe → feed appears and
      fetches.
- [ ] OPML import (3-level) → report dialog → feeds appear with staggered fetches; export
      round-trips.
- [ ] Mark read / star persist; "Mark All Read" shows a 10 s undo that restores exactly those
      ids; scrolling never marks read.
- [ ] Retention runs in the background without a UI stall; a 600-article feed prunes to 500.
- [ ] `tide_ui_tests` green under `QT_QPA_PLATFORM=offscreen`; `Tide.app --smoke` green;
      `scripts/verify_bundle.sh` green.
- [ ] Empty / Loading / Error / Offline states exist for every pane (`05 §1`).

## Lanes

T4.1 is the UI seam. Once T4.1 lands:
- **Parallel:** `T4.5a` (pure backend `src/services/ingest_pipeline.*` + CLI `--import-opml`) ∥ `T4.2 → T4.3 → T4.4` (pure UI `src/ui/`).
- **After `T4.2` & `T4.5a`:** `T4.5b` (dialogs, `icon_decoder_qt`, OPML export menu).
- **Last:** `T4.6` (read/star/undo, retention, `tide_bundle` + `verify_bundle.sh` M1 gate).

## Verification budget

| Claim | Check | Cap |
|---|---|---|
| Shell + view states render offline | `ctest -R ui_shell` (offscreen) asserts four states per pane | 1 h |
| Sidebar counts stay consistent | `ctest -R sidebar_model` compares against repository counts after ingest/read/delete deltas | 1 h |
| List paging + in-place patching | `ctest -R article_model` keyset paging, insert/move/remove, no duplicate rows | 1.5 h |
| Reader is async and non-blocking | `ctest -R reader_view` asserts < 50 ms open with 20 remote images, generation guard drops stale images | 1 h |
| Ingest end-to-end | `ctest -R ingest_pipeline` against the local fixture: parse → sanitize → store → deltas | 1.5 h |
| Undo correctness | `ctest -R undo` restores exact ids while new articles arrive | 1 h |
| Bundle | `scripts/verify_bundle.sh` + `--smoke` (manual HTTPS check labelled `[manual]`) | 1 h |

## Rollout / rollback

First phase that creates a user data directory. Rollback = delete
`~/Library/Application Support/Tide/` (dev only; no released version exists yet).

## Risks

- **This phase overruns.** Mitigation: T4.3 is the designated split point — if the list model
  is not green in its cap, phase 4 stops and T4.4–T4.6 move to phase 4b rather than being
  rushed.
- **Thread-affinity mistakes** (model signals emitted from the storage thread) cause
  intermittent crashes. Mitigation: every model update is connected with
  `Qt::QueuedConnection` and asserted in an offscreen test.
- **`QTextBrowser` resource loading is synchronous**, so a naive implementation freezes the
  reader. Mitigation: T4.4 implements the placeholder + `renderGeneration_` pattern from
  `05 §4.1` and asserts it with a slow fixture.

## Human review

Gate: the M1 checklist above with quoted evidence, plus the explicit question **"ship M1 and
re-evaluate, or continue to M2?"** See [USER_FEEDBACK.md](../USER_FEEDBACK.md).
