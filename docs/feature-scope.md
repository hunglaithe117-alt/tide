# Feature Scope — Tide (100% Free, Zero Artificial Limits)

Tide is a local-first **macOS** and **Linux** RSS / Atom / JSON Feed reader written in C++17 and Qt 6.

## Core Principle: No Tiers, No Paywalls, No Artificial Limits

**Tide has no accounts, no plans, no tiers, no quotas, and no feature gates.** Every capability below is included for free and bounded only by local disk, memory, and polite network behavior. Subscriptions can be migrated directly from Feeder via OPML.

## Complete Capability Matrix

| Domain | Capability | Tide Specification (Free & Unlimited) | Status |
|---|---|---|---|
| **Subscriptions & Polling** | Feed subscriptions | Unlimited (local disk bound; tested to 500+ feeds / 200k+ articles) | Implemented |
| | Polling interval | Configurable down to 1 min globally or per-feed (`max(user_interval, <ttl>)`) | Implemented |
| | Post retention | Configurable per-feed and globally (default 500/feed, 200k global; `0` = unlimited); starred and recent unread posts protected | Implemented |
| | Live background updates | Automatic background scheduler pushes new articles into views without reload | Implemented |
| | Feed autodiscovery | Paste any website URL to discover `<link rel="alternate">` and common feed paths | Implemented |
| | OPML import & export | Recursive nested folder OPML import (with report & retry) and export | Implemented |
| | **Browser extension** | **Tide RSS Clipper** (Chrome MV3): auto-detects RSS/Atom/JSON, YouTube, Reddit, and GitHub feeds (including already-open tabs); adds via Native Messaging IPC when Tide is running or headlessly to `tide.db` when closed. Guided setup in **Tools → Chrome Extension...** | Implemented |
| **Organization & Search** | Folders | Arbitrary nested folders with custom ordering and unread counts | Implemented |
| | Tags / labels | Many-to-many tags on both articles and feeds with color coding and drag-drop shelf | Implemented |
| | Full-text search | SQLite FTS5 across **all** stored articles (title, body, author, notes) with filters (`feed:`, `folder:`, `tag:`, `is:unread`, `is:starred`, `after:`, `before:`), relevance or date sort, and snippet highlights | Implemented |
| | Saved searches | Persist any search query as a live sidebar smart view, with optional new-match alerts | Implemented |
| **Reading & Curation** | Icon-rail 3-zone UI + Reader | Rail (Home / Feeds / Discover / Settings), Summary / Title / Cards list styles, sticky day/year headers, sanitized HTML, async disk-cached images, themes, full keyboard navigation (`j/k/m/s/o/e/n/t/l/r/`), VoiceOver/accessibility | Implemented |
| | Star, read/unread & undo | Opening an article marks it read; scrolling/hovering never does; 10 s undo for mark-read and mark-all-read | Implemented |
| | Notes & annotations | Per-article notes stored locally and indexed by FTS5 | Implemented |
| | Full-text extraction | Local Readability-style HTML5 extraction (`lexbor`) for truncated feeds (auto or on-demand), preserving original feed HTML | Implemented |
| | Listen (TTS) | Unlimited local text-to-speech via `AVSpeechSynthesizer` (macOS) or `spd-say`/`espeak-ng` (Linux) | Implemented |
| **Automation & Views** | Desktop notifications | Native `UNUserNotificationCenter` (macOS) or `notify-send` (Linux) with per-feed coalescing, throttling, quiet hours, and click-to-open | Implemented |
| | Rules & filters | Unlimited ordered rule trees scoped to all/folder/feed (`contains`, `equals`, `matches`, `in_domain`, optional `ai_matches`) with actions: `mark_read`, `star`, `tag`, `notify`, `hide`, `webhook`, `stop` | Implemented |
| | Duplicate filter | Automatic cross-feed duplicate grouping by normalized content hash within 7/14/30-day windows (originals preserved) | Implemented |
| | Briefing / Digest | In-app "Today" briefing grouping top/unread items by folder, feed, or tag | Implemented |
| | Local Dashboard | Customizable multi-card local dashboard view | Implemented |
| | CSV export | Export any view to CSV | Implemented |
| **Additional Sources** | Native source adapters | YouTube channels/playlists, Mastodon, Bluesky, Telegram public channels, Google News queries, CSS-selector HTML scraping (`lexbor`), iCalendar (`.ics`) feeds, and IMAP email newsletters (credentials in OS keychain / Secret Service) | Implemented |
| **Output, AI & Sync** | Outbox integrations | Reliable local `outbox` delivery with retries/backoff to Slack, Discord, Microsoft Teams, Telegram bots, SMTP email, and custom webhooks (HMAC-capable; secrets in keychain) | Implemented |
| | Static publishing | Export any folder, tag, or saved search to static RSS 2.0 XML, JSON Feed, and embeddable HTML files on disk | Implemented |
| | AI summaries, translation & rules | Opt-in, zero-quota BYO OpenAI-compatible endpoint (local Ollama/LM Studio or remote API, key in keychain), cached in `article_ai`, selector suggestions, `ai_matches` rules, and global kill-switch | Implemented |
| | Local MCP server | Optional read-only stdio MCP server (`Tide --mcp`), off until enabled in Settings | Implemented |
| | Multi-device sync (optional) | Optional self-hosted FreshRSS / Google Reader API sync adapter (local-only by default) | Implemented |
| **Platforms & Packaging** | macOS 15.0+ | Self-contained `Tide.app` (with `Tide.icns`), DMG packager (`scripts/package.sh`), Keychain, Dock badge, `SMAppService` login item, notarization script (`scripts/notarize.sh`) | Implemented |
| | Linux | XDG paths, `secret-tool`, `notify-send`, XDG autostart, `spd-say`/`espeak-ng`, `.desktop` + `tide://` MIME, `.tar.gz`/`.deb` packager (`scripts/package_linux.sh`), user installer (`scripts/install_linux.sh`) | Implemented (unverified on a live Linux host) |

## Migration Path from Feeder

1. Export OPML from Feeder (`Settings → Import/Export → Export OPML`).
2. Import the OPML file into Tide (`File → Import OPML…` or `Cmd+I`); nested folder hierarchy is preserved and initial fetches are paced at 20 feeds per batch.
3. No Feeder account, credentials, or cloud API dependency exists anywhere in Tide.

## True Non-Goals (Cloud SaaS Only)

- Proprietary Feeder cloud sync API and accounts
- Multi-user team workspaces, SSO, and billing/invoicing
- Tide-hosted newsletter sending servers or Tide-hosted public web hosting (replaced locally by IMAP newsletter ingestion and static RSS/JSON/HTML export)
- Mobile apps (desktop macOS & Linux focus)

## Related Docs

- [architecture.md](architecture.md) — Dependency DAG, threading model, ADRs, budgets
- [RELEASE.md](RELEASE.md) — 0.1.0 release notes, known limitations, benchmarks
- [LINUX.md](LINUX.md) — Linux build, install, packaging, and platform differences
- [../extensions/tide-chrome/README.md](../extensions/tide-chrome/README.md) — Chrome extension setup
