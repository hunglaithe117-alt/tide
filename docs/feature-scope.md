# Feature Scope — Tide (100% Free, Zero Artificial Limits)

Tide is a local-first macOS RSS / Atom / JSON Feed reader written in C++17 and Qt 6.

## Core Principle: No Tiers, No Paywalls, No Artificial Limits

The inspiration/migration source is `/Applications/Feeder.app` (feeder.co 5.4.2, an iPadOS React Native build running on macOS, bundle `feeder.co-ios`), which locks core reading capabilities behind Free / Plus / Professional subscription tiers (200-feed cap, 30-minute minimum polling, 50 stored posts per feed, 25-post search cap, locked rules/filters, locked dashboard/digest, locked TTS, locked integrations).

**Tide has no plans, no tiers, no quotas, and no feature gates.** Every capability below is included for free and bounded only by local disk, memory, and polite network behavior.

## Complete Capability Matrix

All capabilities below are first-class features of Tide:

| Domain | Capability | Tide Specification (Free & Unlimited) | Engineering Milestone |
|---|---|---|---|
| **Subscriptions & Polling** | Feed subscriptions | Unlimited (local disk bound; tested to 500+ feeds / 200k+ articles) | M1 |
| | Polling interval | Configurable down to 1 min globally or per-feed (`max(user_interval, <ttl>)`) | M1 / M2 |
| | Post retention | Configurable per-feed and globally (default 500/feed, 200k global; `0` = unlimited); starred and recent (<30d fetched) unread posts protected | M1 / M2 |
| | Live background updates | Automatic background scheduler pushes new articles into views without reload | M1 / M2 |
| | Feed autodiscovery | Paste any website URL to discover `<link rel="alternate">` and common feed paths | M1 |
| | OPML import & export | Recursive nested folder OPML import (with report & retry) and export — primary migration path from Feeder | M1 |
| **Organization & Search** | Folders | Arbitrary nested folders with custom ordering and unread counts | M1 / M2 |
| | Tags / labels | Many-to-many tags on both articles and feeds with color coding | M2 |
| | Full-text search | SQLite FTS5 across **all** stored articles (title, body, author, notes) with filters (`feed:`, `folder:`, `tag:`, `is:unread`, `is:starred`, `after:`, `before:`), relevance or date sort, and snippet highlights | M2 |
| | Saved searches | Persist any search query as a live sidebar smart view | M2 |
| **Reading & Curation** | Article list + Reader view | Virtualized 3-pane UI, sanitized HTML, async disk-cached images, dark/light/custom typography, keyboard navigation (`j/k/m/s/o/r/`), VoiceOver accessibility | M1 / M2 |
| | Star, read/unread & undo | Explicit, undoable read state: opening an article marks it read while scrolling or hovering never does; 10-second undo for mark-read and mark-all-read (including collapsed duplicates) | M1 / M2 |
| | Notes & annotations | Per-article markdown/plain notes stored locally and indexed by FTS5 | M2 |
| | Full-text extraction | Local Readability-style HTML5 extraction (`lexbor`) for truncated feeds (auto-threshold or on-demand), preserving original feed HTML | M3 |
| | Listen (TTS) | Unlimited local text-to-speech via native macOS `AVSpeechSynthesizer` (play/pause, rate, voice selection) | M3 |
| **Automation & Views** | Desktop notifications | Native macOS `UNUserNotificationCenter` banners with per-feed coalescing, 15-min throttling, quiet hours, and click-to-open | M2 |
| | Rules & filters | Unlimited ordered rule trees scoped to all/folder/feed (`contains`, `equals`, `matches`, `in_domain`, etc.) with actions: `mark_read`, `star`, `tag`, `notify`, `hide`, `webhook`, `stop` | M3 |
| | Duplicate filter | Automatic cross-feed duplicate detection and grouping by normalized content hash within a configurable time window (originals preserved) | M3 |
| | Briefing / Digest | In-app "Today" briefing grouping top/unread items by folder, feed, or tag | M3 |
| | Local Dashboard | Customizable multi-card local dashboard view (pinned feeds, folders, tags, saved searches, unread summaries) | M3 |
| **Additional Sources** | Native source adapters | Built-in adapters for YouTube channels/playlists, Mastodon, Bluesky, Telegram public channels, Google News queries, CSS-selector HTML scraping (`lexbor`), and IMAP email newsletters (credentials in macOS Keychain) | M4 |
| **Output, AI & Sync** | Webhooks & chat integrations | Reliable local `outbox` delivery with retries/backoff to Slack, Discord, Microsoft Teams, and custom webhooks (HMAC-capable; secrets in Keychain) | M4 |
| | Static publishing | Local export of any folder, tag, or saved search to static RSS 2.0 XML + HTML files on disk (on change or on timer) | M4 |
| | AI summaries & translation | Opt-in, zero-quota BYO OpenAI-compatible endpoint (local Ollama/LM Studio or remote API, key in Keychain), cached in `article_ai`, with global kill-switch | M4 |
| | Multi-device sync (optional) | Optional self-hosted FreshRSS / Google Reader API sync adapter (Null/local-only by default) | M4 |

## Migration Path from Feeder

1. Export OPML from Feeder (`Settings → Import/Export → Export OPML`).
2. Import the OPML file into Tide (`File → Import OPML…`); nested folder hierarchy is preserved and initial fetches are paced at 20 feeds per batch.
3. No Feeder account, credentials, or cloud API dependency exists anywhere in Tide.

## True Non-Goals (Cloud SaaS Only)

Because Tide is a 100% free, local-first single-machine desktop application, the following server-hosted SaaS items are intentionally out of scope:
- Proprietary Feeder cloud sync API and accounts
- Multi-user team workspaces, SSO, and billing/invoicing
- Tide-hosted newsletter sending servers or Tide-hosted public web hosting (replaced locally by IMAP newsletter ingestion and static RSS/HTML export)
- Mobile apps (macOS 13+ Apple Silicon primary)

## Engineering Delivery Milestones (Build Order, Not Paid Plans)

Milestones exist strictly to sequence engineering and testing cleanly—every milestone delivers free, unlimited functionality:

- **M1 — Vertical Slice:** Build/Conan/Qt baseline, single storage thread (`001_init.sql`), async network fetcher with 10 MB streaming cap, RSS/Atom/JSON parser, `lexbor` allowlist sanitizer, 3-pane UI, add feed + autodiscovery, recursive OPML import/export, mark read/star + undo, retention pruning, `.app` bundle smoke test.
- **M2 — Daily-Driver Complete:** Nested folders, tags, FTS5 full-text search + saved searches, background scheduler + backoff + sleep/idle awareness, macOS notifications, sticky day-grouped list headers, async `ImageCache`, notes/annotations, themes, full keyboard shortcuts, 500-feed perf pass.
- **M3 — Reading Power & Automation:** Rules & filters engine + editor UI, duplicate filter, async post-ingest full-text extraction (`ContentExtractor`), in-app Briefing/Digest, local Dashboard, unlimited macOS TTS (`AVSpeechSynthesizer`).
- **M4 — Extended Sources, Output, AI & Sync:** Source adapters (YouTube, Mastodon, Bluesky, Telegram, Google News, HTML scrape, IMAP), webhook/Slack/Discord/Teams outbox, static RSS/HTML publishing, opt-in BYO-key AI summaries/translation, optional FreshRSS/Google Reader sync.
- **M5 — Hardening & Release:** Fuzzing (`libFuzzer`), 200k-article performance verification, VoiceOver accessibility pass, notarized macOS release, full Feeder OPML migration dry-run.
