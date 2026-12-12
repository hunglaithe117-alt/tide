# Feature scope — Feeder parity plan

Reference: feeder.co (Really Simple AB), app version 5.4.2 installed at
`/Applications/Feeder.app` — the iPadOS build running on macOS, bundle id
`feeder.co-ios`. Free-tier limits the design must remove: 200 feeds, 30-minute
minimum polling, 50 posts kept per feed, no search beyond the latest 25 posts,
no rules/filters, no email alerts, no dashboard, no integrations.

Working name for the replacement: **Tide** (placeholder).

## Tier mapping

| Capability | Feeder Free | Plus | Professional | Tide target |
|---|---|---|---|---|
| Feed subscriptions | 200 | 2,500 | 10,000 | Unlimited (local disk bound) |
| Minimum poll interval | 30 min | 5 min | 1 min | 1 min, per-feed override |
| Post retention per feed | 50 | 100 | 1,000 | Configurable, default 500 |
| New posts without reload | – | yes | yes | v1 (scheduler push) |
| Full-text search | last 25 | all | all | v1 (SQLite FTS5) |
| Folders | yes | yes | yes | v1 |
| Tags / labels | yes | yes | yes | v2 |
| Star / save / notes | star | + notes, annotations | + | v1 star, v2 notes |
| OPML import/export | yes | yes | yes | v1 (migration path) |
| Keyboard shortcuts | yes | yes | yes | v1 |
| Desktop notifications | yes | yes | yes | v1 |
| Reader view | partial | partial | partial | v1 + v2 extraction |
| Rules and filters | – | yes | yes | v2 |
| Duplicate filter | – | – | yes | v2 |
| Briefing / digest | – | yes | yes | v2 (in-app "Today") |
| Dashboard | – | yes | yes | v2 (local view) |
| Listen (TTS) | – | – | yes (5/day) | v2 (AVSpeechSynthesizer) |
| AI summaries | 2/day | 10/day | 60/day | v3, opt-in, BYO API key |
| Translate | – | 10/day | 5,000/day | v3, opt-in |
| More sources (Telegram, calendar, HTML scrape) | – | yes | yes | v3 adapters |
| YouTube / Mastodon / Bluesky / Google News | yes | yes | yes | v3 adapters |
| Email newsletters (IMAP) | inbox | inbox | inbox | v3 adapter |
| Slack / Teams / Discord / webhooks / Zapier | – | – | yes | v3 webhook outbox |
| Publish RSS/HTML/widgets | – | – | yes | v3 static export |
| Team sharing, SSO, invoicing | – | – | yes | Excluded |
| Hosted newsletter sending | – | – | yes (100) | Excluded |
| Feeder cloud sync | yes | yes | yes | Excluded; optional self-hosted sync adapter |

## Migration path

Feeder's subscriptions live in its cloud account. The portable artifact is OPML:

1. Feeder web/app: Settings → Import/Export → export OPML (folders preserved as
   nested outlines).
2. Tide v1 imports the OPML, then fetches each feed directly.
3. No account, no credential dependency on feeder.co.

## What "all features" excludes

Feeder's paid value is partly cloud services that a local app cannot own:
multi-device sync, team sharing, hosted publishing/newsletters, managed AI
quotas, and per-account billing. Tide replaces the *reading* capability set and
reimplements publish/integrations as local equivalents. Anything that requires
a server is either dropped or offered as an optional adapter (self-hosted sync,
static export, user-supplied AI key).

## Release cuts

**v1 — usable daily reader.** Subscribe/add by URL or OPML, folders, unread
counts, article list + reader view, star, mark read/unread, search, background
polling with conditional GET and backoff, notifications, dark mode, keyboard
navigation, feed autodiscovery for pasted site URLs.

**v2 — reading power.** Tags, saved searches, rules and filters, duplicate
filter, retention settings, full-text extraction for truncated feeds, in-app
digest, notes/annotations, TTS, per-feed overrides, import from Feeder OPML with
folder mapping.

**v3 — sources and output.** Source adapters (YouTube, Mastodon, Bluesky,
Telegram, Google News, HTML scrape, IMAP newsletters), webhook/Slack/Discord
outbox, static RSS/HTML publishing, optional AI summaries/translation via an
OpenAI-compatible endpoint, optional self-hosted sync (FreshRSS / Google Reader
API).
