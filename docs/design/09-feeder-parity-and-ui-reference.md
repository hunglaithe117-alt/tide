# 09 — Feeder Parity and UI Reference

**Parent baseline:** [feature-scope.md](../feature-scope.md) · **Architecture:** [architecture.md](../architecture.md)

Tide replaces Feeder, so it follows Feeder's functions and layout. It uses its own name, icons (`Tide.icns`),
colours and code: no Feeder asset, logo or text is copied. There is no upgrade banner, plan
or quota anywhere.

## 1. Feature parity overview

| Feeder (paid) | Tide (implemented, free & unlimited) |
|---|---|
| Feed count, 1–5 min checks, stored posts, full search | No limits; 1 min floor |
| Live updates without reload | Incremental `ArticlesInserted` deltas |
| Compact mode | List styles Summary / Title / Cards |
| Notes, folders, collections | Notes, nested folders, tags + drag-drop shelf |
| Rules and filters | Rule engine and editor |
| Duplicate filter (7/14/30 days) | Non-destructive grouping with the same windows |
| Briefing, dashboard | In-app Briefing and Dashboard views |
| Listen to articles | Native macOS `AVSpeechSynthesizer` / Linux `spd-say` or `espeak-ng`, unlimited |
| Telegram, RSS from HTML, newsletters | Source adapters (plus YouTube, Mastodon, Bluesky, Google News) |
| Slack, Teams, Discord, webhooks, Zapier | Outbox (Zapier through a webhook) |
| Published RSS | Static RSS 2.0, JSON Feed, and embeddable HTML |
| AI summaries and translation | User's own key or local model |
| CSV export | Export any view to CSV |
| Search alerts | Notify on new matches of a saved search |
| Email alerts and summaries | Outbox target: the user's SMTP server |
| Post to Telegram | Outbox target: the user's bot |
| Google Calendar source | iCalendar (`.ics`) adapter for any calendar URL |
| AI rules (`ai_matches`) & AI feeds | Description-matching rule condition and AI-suggested CSS selectors (off until AI is enabled) |
| AI assistant access (MCP) | `Tide --mcp`: local, read-only stdio server, off by default |
| Browser extension | **Tide RSS Clipper** (Chrome MV3): auto-scans RSS/Atom/JSON, YouTube, Reddit, GitHub; adds directly even when Tide is closed |

Not covered, because each needs a hosted service or a commercial data contract: team members and
billing, SSO, hosted public dashboards, newsletter subscriber lists, news-agency, pharma and
government database connectors.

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
count on the Dock icon, how posts open, notifications, retention, AI, sync, MCP assistant,
**Browser extension** (also reachable via **Tools → Chrome Extension...** with a hero intro card,
1-click **Set up for Chrome** button, and 3-step guide), and storage.

### Reader

Top bar: hide-list button on the left, **Simple** switch on the right (extracted full text on or
off). Bottom bar: share, listen, star, read, tag, AI in the centre; next post on the right. Empty
state is one line of large grey text.

## 3. Differences on purpose

- Feeder embeds the live web page. Tide has no web engine (ADR-003 in [architecture.md](../architecture.md)): it renders
  sanitized feed HTML, extracts full text on demand, and opens the original in the browser.
- Every control has a menu command and a shortcut, and rows are reachable by VoiceOver/accessibility.
