---
phase: 5
name: m2-daily-driver
domain: web-fe
depth: L3
status: plan_pending_review
depends_on: [phase-4-m1-ui-slice]
plan_review: pending
plan_revision_approved: null
approved_by: null
approved_at: null
exit_criteria_met: false
---

# Phase 5 — M2 daily driver

## Goal

Make it a reader you keep open: nested folders, tags, full-text search with saved searches,
sticky day headers, a real image cache, notes, native notifications, themes/preferences, and
the first performance pass at 500 feeds.

## Why it exists

M1 proves the loop. M2 is what makes the loop pleasant and survivable at scale — and the
point where the storage engine's two-lane design and the model's delta patching are stress-
tested for real. After this phase the app is feature-complete against Feeder's daily use.

## Tasks

| # | Task | Blocking | Est. |
|---|---|---|---|
| T5.1 | [Nested folders: tree, drag/drop, folder rules](tasks/T5.1-nested-folders.md) | YES | 8 h |
| T5.2 | [Tags on articles and feeds](tasks/T5.2-tags.md) | YES | 6 h |
| T5.3 | [FTS5 search UI and saved searches](tasks/T5.3-search-and-saved-searches.md) | YES | 8 h |
| T5.4 | [Sticky day headers](tasks/T5.4-sticky-day-headers.md) | YES | 6 h |
| T5.5 | [Production ImageCache (RAM+disk LRU)](tasks/T5.5-image-cache.md) | YES | 6 h |
| T5.6a | [macOS Platform Bridges (all 5 bridges)](tasks/T5.6a-macos-platform-bridges.md) | YES | 8 h |
| T5.6b | [Notes drawer + NotificationService](tasks/T5.6b-notes-and-notifications.md) | YES | 6 h |
| T5.6c | [Preferences, Feed Settings/Diagnostics, Licenses, Themes](tasks/T5.6c-preferences-dialogs-and-themes.md) | YES | 8 h |
| T5.7 | [500-feed performance pass + Release bench harness](tasks/T5.7-performance-pass.md) | YES | 8 h |

## Exit criteria (`08 §7` M2)

- [ ] Nested folders survive restart, drag-reorder, reparent (cycle-rejected), and delete
      (subfolders removed, feeds moved to root, rule count reported).
- [ ] Tags apply to articles and feeds, filter the list, and cascade on delete.
- [ ] `feed:LWN is:unread after:7d "C++"` returns ranked results with snippets; a saved search
      re-runs live from the sidebar.
- [ ] Sticky headers track scroll, slide correctly, and are skipped by `j`/`k`.
- [ ] Image cache survives restart, evicts at 200 MB, and a stale callback never touches the
      wrong document.
- [ ] Notes autosave at 600 ms, are searchable, and survive a kill.
- [ ] Notifications fire per feed at most every 15 min, respect quiet hours and per-feed mute,
      and clicking opens the article.
- [ ] All 5 macOS bridges (`power_bridge.mm`, `notification_bridge.mm`, `dock_badge_bridge.mm`,
      `login_item_bridge.mm`, `keychain_bridge.mm`) implemented and verified (incl. real
      `FetchScheduler` pause check and `[manual]` Keychain round-trip).
- [ ] `FeedSettingsDialog`, `FeedDiagnosticsDialog`, `PreferencesDialog` (live `logging.level`,
      remappable shortcuts, Advanced actions), and `About → Third-Party Licenses` exist and pass tests.
- [ ] `tide_bench` on `conan-release` meets every `architecture.md` §6 budget at 500 feeds / 200k articles.

## Lanes

- Serial: `T5.1 → T5.2` (both touch `SidebarModel` and context menus).
- Parallel Batch A after `T5.2`: `T5.3 ∥ T5.5 ∥ T5.6a` (disjoint: search UI, `image_cache`, `src/platform/mac/*.mm`).
- Parallel Batch B after Batch A: `T5.4 ∥ T5.6b` (`T5.4` depends on `T5.3` `article_delegate.*`; `T5.6b` depends on `T5.3` search + `T5.6a` `notification_bridge.mm`).
- After Batch B: `T5.6c` (consumes `T5.5` clear-cache + `T5.6a` bridges + `T5.6b` notifications), then `T5.7` last.

## Verification budget

| Claim | Check | Cap |
|---|---|---|
| Folder tree integrity | `ctest -R folder` (cycle, cascade, ordering) + `QAbstractItemModelTester` | 1.5 h |
| Tag scoping | `ctest -R tag` filter/cascade counts | 1 h |
| Search correctness and speed | `ctest -R search` (1k fixture in T5.3; 200k p95 ≤ 30 ms in T5.7 Release) | 2 h |
| Sticky header behaviour | `ctest -R sticky` scroll-offset → header text mapping | 1 h |
| Cache bounds and staleness | `ctest -R image_cache` eviction (2 MB cap / 3 MB data) + generation guard | 1 h |
| Platform bridges & notifications | `ctest -R 'notification|notes'` + `tide_platform_mac_tests` + `[manual]` Keychain | 1.5 h |
| Perf budgets | `conan-release` `tide_bench --feeds 500 --articles 200000` | 2 h |

## Rollout / rollback

Adds `folder.position`/`feed.position` usage and `tag` rows. No schema migration (T0.3 froze
the columns). Deleting a folder is the only destructive operation; it is guarded by a dialog
that reports cascades.

## Risks

- **`SidebarModel` grows three responsibilities at once** (folders, tags, saved searches).
  Mitigation: T5.1 and T5.2 each land their own row type behind the existing
  `internalId()`/type-tag scheme, and each has its own model-tester test.
- **Search UI invites scope creep** (highlighting in the reader, cross-view search history).
  Mitigation: T5.3 stops at list + snippets + saved searches; reader-side highlighting is not
  in M2.
- **The perf pass fails after the fact.** Mitigation: `tide_bench` skeleton is created in
  T5.7 *before* the numbers are measured, and the phase gate requires the numbers, not a
  claim.

## Human review

Gate: M2 checklist with `tide_bench` output quoted. Confirm whether notifications default on
(design says yes) — that is a first-run permission prompt.
