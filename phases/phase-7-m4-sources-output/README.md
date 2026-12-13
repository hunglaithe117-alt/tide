---
phase: 7
name: m4-sources-output
domain: mixed
depth: L3
status: plan_pending_review
depends_on: [phase-6-m3-reading-power]
plan_review: pending
plan_revision_approved: null
approved_by: null
approved_at: null
exit_criteria_met: false
---

# Phase 7 — M4 sources, output, AI, sync

## Goal

Everything that leaves the RSS loop: seven source adapters, reliable webhook delivery, static
publishing, opt-in BYO-key AI, and optional self-hosted sync — all local-first, all free, all
behind interfaces that fail visibly.

This is the largest phase and the one with the most third-party fragility. It is deliberately
last before hardening: nothing here is required for the app to be a good reader.

## Why it exists

`feature-scope.md` M4 promises capabilities Feeder paywalls. They are also the features that
rot fastest (scraping, third-party APIs), so each adapter is a bounded task with a fixture and
a "degraded" surface rather than a row in a table.

## Tasks

| # | Task | Blocking | Est. |
|---|---|---|---|
| T7.1 | [SourceAdapter framework + scheduler/ingest wiring + RssAdapter](tasks/T7.1-source-adapter-framework.md) | YES | 8 h |
| T7.2 | [YouTube, Google News, Mastodon adapters](tasks/T7.2-http-adapters-a.md) | YES | 8 h |
| T7.3 | [Bluesky, Telegram, HTML scrape adapters](tasks/T7.3-http-adapters-b.md) | YES | 8 h |
| T7.4a | [`tide_net`: `ImapProtocol`, `ImapSession`, TLS `LocalImapFixture`](tasks/T7.4a-imap-session-and-fixture.md) | YES | 8 h |
| T7.4b | [`tide_services`: MIME/RFC2047 decoder + `ImapAdapter`](tasks/T7.4b-imap-mime-and-adapter.md) | YES | 8 h |
| T7.5 | [OutboxWorker + Keychain targets + Share menu](tasks/T7.5-outbox-worker.md) | YES | 8 h |
| T7.6 | [PublishService (RSS + HTML) + `PublishTargetRepository`](tasks/T7.6-publish-service.md) | YES | 6 h |
| T7.7 | [AiService (`Interactive` lane) + UI kill switch](tasks/T7.7-ai-service.md) | YES | 6 h |
| T7.8 | [SyncBackend (Null + FreshRSS/GReader) + `sync_dirty` write hooks](tasks/T7.8-sync-backend.md) | YES | 10 h |

## Exit criteria (`08 §7` M4)

- [ ] Each adapter converts its fixture into `ParsedFeed`/`ParsedItem` with stable GUIDs, and a
      broken fixture surfaces as a feed error in diagnostics, not an empty list.
- [ ] `OutboxWorker` retries 3× with backoff, dead-letters, and never writes a URL or secret to
      SQLite or logs.
- [ ] `PublishService` emits RSS 2.0 that `FeedParser` can re-parse, and self-contained HTML,
      both atomically and only inside the configured directory.
- [ ] `AiService` performs zero network I/O when `ai.enabled == false`, and caches results in
      `article_ai`.
- [ ] `FreshRssSyncBackend` union-merges subscriptions, pushes read/star before pulling, and
      records an offline unsubscribe (`sync_dirty` widening from T0.3).
- [ ] Keychain is the only secret store; a grep of `tide.db` and logs finds no secret.

## Lanes

- `T7.1` first (framework + `FetchScheduler`/`IngestPipeline` wiring).
- Parallel Batch A (pure backend/net, disjoint files): `T7.2` ∥ `T7.4a → T7.4b`.
- Serial UI-touching adapters & output (avoids `PreferencesDialog` / `AddFeedDialog` /
  `AppController` merge collisions): `T7.3 → T7.5 → T7.6 → T7.7 → T7.8`.

## Verification budget

| Claim | Check | Cap |
|---|---|---|
| Adapter normalization is uniform | `ctest -R adapter_` (one fixture per adapter) | 2 h |
| IMAP state machine | `ctest -R imap` against a local TLS fixture | 2 h |
| Outbox retry/dead-letter | `ctest -R outbox` with 500/429/2xx fixtures + log scan | 1.5 h |
| Publish round-trip | `ctest -R publish` re-parses output with `FeedParser` | 1 h |
| AI kill switch | `ctest -R ai_service` + `ctest -R ai_kill_switch_ui` asserts zero requests & hidden UI | 1 h |
| Sync merge/conflict | `ctest -R sync_backend` mock GReader with conflict vectors & `sync_dirty` hooks | 2 h |
| Secret hygiene | grep `tide.db` for fixture secrets; log scan | 0.5 h |

## Rollout / rollback

Adapters are opt-in per feed (`source_kind`), publishing writes to a user directory (never
deleted by the app), AI is off by default, sync defaults to `NullSyncBackend`. Disabling any
integration or sync target must also offer a cleanup action to delete orphaned Keychain entries
(`webhook.*`, `imap.*`, `ai.api_key`, `sync.token`), purge `outbox` dead-letter rows, and
clear `sync_dirty` when switching back to `NullSyncBackend` so tables never grow unboundedly.

## Risks

- **Third-party shape drift** (Bluesky RSS endpoint, Telegram web preview). Mitigation: each
  adapter has a checked-in fixture and a diagnostics surface; the phase gate runs fixtures, not
  the network.
- **Scraping politeness**: Telegram ≥ 15 min, HTML scrape per-host limiter, IMAP on a 15 min
  poll. Enforced by the adapter config, asserted in tests.
- **Keychain prompts**: `kSecAttrAccessibleAfterFirstUnlock` and a single service id keep the
  prompt count to one.

## Human review

Gate: M4 checklist with fixtures, plus explicit confirmation that M4 is wanted at all — every
item here is optional depth past a complete reader.
