# 09 — Feeder Parity and UI Reference

**Parent baseline:** [feature-scope.md](../feature-scope.md) · **Decision:** D-019

Tide replaces Feeder, so it follows Feeder's functions and layout. It uses its own name, icons,
colours and code: no Feeder asset, logo or text is copied. There is no upgrade banner, plan
or quota anywhere.

Sources: the installed app (viewed 2026-12-25) and Feeder's public pricing and feature pages (read
2026-12-25).

## 1. Paid features and where Tide covers them

| Feeder (paid) | Tide | Task |
|---|---|---|
| Feed count, 1–5 min checks, stored posts, full search | No limits; 1 min floor | T2.5, T1.6, T5.3 |
| Live updates without reload | `ArticlesInserted` deltas | T4.3 |
| Compact mode | List styles Summary / Title / Cards | T4.3 |
| Notes, folders, collections | Notes, folders, tags | T5.1, T5.2, T5.6b |
| Rules and filters | Rule engine and editor | T6.1–T6.3 |
| Duplicate filter (7/14/30 days) | Grouping with the same windows | T6.5 |
| Briefing, dashboard | Briefing and dashboard views | T6.6a |
| Listen to articles | macOS speech, unlimited | T6.6b |
| Telegram, RSS from HTML, newsletters | Source adapters | T7.3, T7.4 |
| Slack, Teams, Discord, webhooks, Zapier | Outbox (Zapier through a webhook) | T7.5 |
| Published RSS | Static RSS and HTML | T7.6 |
| AI summaries and translation | User's own key or local model | T7.7 |
| **CSV export** | Export any view to CSV | **T5.8 (new)** |
| **Search alerts** | Notify on new matches of a saved search | **T5.8 (new)** |
| **Email alerts and summaries** | Outbox target: the user's SMTP server | **T7.9 (new)** |
| **Post to Telegram** | Outbox target: the user's bot | **T7.9 (new)** |
| **Google Calendar source** | iCalendar (.ics) adapter for any calendar URL | **T7.10 (new)** |
| **Published JSON feed, website widget** | JSON Feed and embeddable HTML from T7.6 | **T7.6 (extended)** |
| **Rules that match a description (AI)** | `ai_matches` condition, off until AI is on | **T7.11 (new)** |
| **AI feeds** | AI-suggested CSS selectors for the HTML adapter | **T7.11 (new)** |
| **AI assistant access (MCP)** | `Tide --mcp`: local, read-only, off by default | **T7.12 (new)** |

Not covered, because each needs a hosted service or a commercial data contract: team members and
billing, SSO, hosted public dashboards, newsletter subscriber lists, news-agency, pharma and
government database connectors. Twitch needs a registered developer key, so it is left out until the
user asks for it.

## 2. Window layout

Three zones, replacing the plain three-pane sidebar of `05 §1`:

1. **Icon rail**, about 38 pt, vertically centred: Home, Feeds, Discover, Settings. The accent colour
   marks the active one. Rail and list share a pale surface; the reader is white (dark theme:
   equivalents).
2. **List pane**, about 290 pt, resizable. Its content depends on the rail.
3. **Reader pane**, with a button that hides or shows zones 1 and 2.

### Home and a feed's page

- Tabs **All posts | Unread (count) | Starred** with an accent underline.
- A feed or folder page adds a header: back, icon and name, **Edit** (feed settings).
- Search field above the list. Day headers for recent posts, year headers for old ones, with a round
  display-options button on the right (list style, sort order).
- Summary row: favicon and "Feed · time" muted, green NEW mark, bold title, two-line excerpt,
  thumbnail on the right, then actions: listen, share, tag, star, mark read. Read rows are dimmed.
- **Title** style is one compact line; **Cards** shows a large image above the title.
- Round accent button at the bottom right: mark all read (with Tide's 10 s undo).

### Feeds

Tabs **My feeds | My folders**. Rows: icon, name, green unread count, chevron. Choosing one drills
down to its page.

### Discover

Centred "Search for feeds or add a URL" field, then two-column cards grouped as Feeds (web and RSS,
newsletters, import a file), Social (Mastodon, Bluesky, Reddit, YouTube, Telegram), and More (Google
News, calendar, HTML page). **Export as OPML** sits at the bottom.

### Settings

One centred column, about 430 pt, of rounded groups: theme thumbnails with "Follow system", unread
count on the Dock icon, how posts open, notifications, retention, AI, language, storage.

### Reader

Top bar: hide-list button on the left, **Simple** switch on the right (extracted full text on or
off). Bottom bar: share, listen, star, read, tag, AI in the centre; next post on the right. Empty
state is one line of large grey text.

## 3. Differences on purpose

- Feeder embeds the live web page. Tide has no web engine (ADR in `architecture.md`): it renders
  sanitized feed HTML, extracts full text on demand, and opens the original in the browser.
- Every control has a menu command and a shortcut, and rows are reachable by VoiceOver.
