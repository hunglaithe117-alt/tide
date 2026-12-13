# 05 — UI, Reader & Interaction Specification

**Parent baseline:** [docs/architecture.md](../architecture.md) · **Status:** Detailed Design (v1.0)

This specification defines Tide's Qt Widgets UI architecture, item models, async `ReaderView` + `ImageCache`, sticky day headers, `UndoManager`, command registry, dialogs, settings schema, and accessibility requirements.

---

## 1. Main Window Layout & View Modes (`src/ui/main_window.*`)

Three-pane horizontal `QSplitter` (with persisted pane widths and window geometry):

```
┌────────────────────┬─────────────────────────────┬──────────────────────────────────┐
│ Sidebar (QTreeView)│ Article List (QListView)    │ ReaderView / Special Views       │
│ ────────────────── │ [Search bar] [Filter][Sort] │ [Toolbar: Read Star Ext TTS AI ↗]│
│ Smart Views        │ ┌─ Today ─────────────────┐ │ Title / Feed / Author / Date     │
│  All Articles  142 │ │ [ico] Title        2m ● │ │ [Tags: +add] [Extract: Orig|Full]│
│  Unread        142 │ │ Excerpt line...      ★  │ │                                  │
│  Today          18 │ │ [ico] Title       14m ● │ │ Sanitized HTML (QTextBrowser)    │
│  Starred        37 │ │ Excerpt...  [+2 dupes]  │ │ Async disk-cached images         │
│  Briefing          │ ├─ Yesterday ─────────────┤ │                                  │
│  Dashboard         │ │ [ico] Title       1d    │ │ ──────────────────────────────── │
│ Saved Searches     │ │ ...                     │ │ [Notes / Annotations drawer]     │
│  Rust Releases   4 │ └─────────────────────────┘ │ [TTS bar] [AI Summary/Translate] │
│ Folders            │ [Undo toast: Marked 42 read │                                  │
│  ▾ Tech         89 │  as read — Undo (9s)]       │                                  │
│    ▪ LWN        12 │                             │                                  │
│    ▪ Lobsters   77 │                             │                                  │
│ Tags               │                             │                                  │
│  ● release      15 │                             │                                  │
└────────────────────┴─────────────────────────────┴──────────────────────────────────┘
Status Bar: [● Online | Last updated: 2m ago | Fetching 2 feeds… | 142 unread]
```

- When **Dashboard** or **Briefing** is selected in the Sidebar, the right 2 panes switch via a `QStackedWidget` to the `DashboardView` (multi-card local grid) or `BriefingView` (grouped daily digest); clicking any card/item opens the article directly in `ReaderView`.
- **Mandatory View States:** Every pane explicitly renders four defined states: `Empty` (actionable CTA, e.g., "Add Feed or Import OPML"), `Loading` (non-blocking subtle spinner), `Error` (inline retry banner, never modal spam), and `Offline` (status badge + full local reading/search continues uninterrupted).

---

## 2. `SidebarModel` (`src/ui/models/sidebar_model.*`)

`SidebarModel : QAbstractItemModel` represents a 4-section tree:
1. **Smart Views:** `All`, `Unread`, `Today` (computed from local midnight `QDate::currentDate().startOfDay().toSecsSinceEpoch()`, refreshed automatically by a midnight `QTimer`), `Starred`, `Briefing`, `Dashboard`.
2. **Saved Searches:** Loaded from `saved_search` ordered by `position`.
3. **Folders & Feeds:** Arbitrary nested tree from `folder` + `feed` (uncategorized feeds appear at root under Folders). Displays `feed.displayTitle()`, cached `QIcon` from `feed.iconBlob` (fallback painted glyph), unread badge count, and red/amber error badge when `disabled || errorCount >= 2`.
4. **Tags:** Loaded from `tag` with color dot and unread count.

**Interactions:**
- **Drag-and-drop:** Reorder folders (`folder.position`), reparent folders (with cycle validation before DB write), drag feeds into/out of folders, drop articles onto a Tag to apply it.
- **Context menus:**
  - Feed: Refresh Now, Mark Feed Read, Rename Feed (`custom_title`), Move to Folder, Edit Feed Settings (poll interval, retention override, notifications, source config), View Fetch Diagnostics, Copy Feed URL, Unsubscribe (confirmation dialog + cancel in-flight fetch + cascade delete).
  - Folder: Mark Folder Read, New Subfolder, Rename, Delete (confirmation: informs user subfolders are deleted and feeds move to root).
  - Tag / Saved Search: Rename, Edit, Delete.
- **Unread count updates:** Driven by `StorageEngine` deltas (`articlesInserted`, `articlesChanged`, `articlesRemoved`, `feedsChanged`) updating an in-memory `QHash<qint64, int> unreadByFeed_` and bubbling sums up parent folders without reloading the tree.

---

## 3. `ArticleListModel` & Sticky Day Headers (`src/ui/models/article_list_model.*`)

### 3.1 Keyset Paging & Delta Patching

- `ArticleListModel : QAbstractListModel` fetches pages of **200 `ArticleListItem`** rows via `ArticleQuery` on `StoragePriority::Interactive`.
- `canFetchMore()` / `fetchMore()` appends older pages using the last row's `KeysetCursor` (`(publishedAt, id)` for date sort, `(rank, id)` for relevance sort).
- **No `QSortFilterProxyModel`:** All filtering (unread-only, search, folder, tag, duplicate collapse) happens in SQLite.
- **In-place delta patching:**
  - Maintains `QHash<qint64, int> rowById_` for `O(1)` lookup.
  - On `articlesChanged(deltas)`: update `isRead`, `isStarred`, `hasNote`, `title` in place and emit `dataChanged`. If `publishedAt` changed, compute new sorted row index and emit `beginMoveRows`/`endMoveRows`. If an article no longer matches the active view (e.g., marked read inside `Unread` view), keep it visible until view switch OR fade it (configurable; default: keep visible during current session so the article doesn't vanish while reading!).
  - On `articlesInserted(ids)`: query lightweight `ArticleListItem` for IDs matching the active `ArticleQuery` and insert at their exact sorted positions with `beginInsertRows`/`endInsertRows`.
  - On `articlesRemoved(ids)`: remove matching rows via `beginRemoveRows`/`endRemoveRows`.

### 3.2 Day-Grouped Sticky Headers (M1 Flat → M2 Sticky)

- **M1:** Flat `ArticleRow` list with custom `ArticleDelegate` (`QStyledItemDelegate`) rendering favicon, title (bold if unread), 1–2 line excerpt, feed name, relative timestamp, unread dot, star icon, note icon, and duplicate badge (`+N`).
- **M2 Sticky Headers:** Model represents rows as `std::variant<DateHeaderRow, ArticleRow>` (group keys: `Today`, `Yesterday`, `Mon, 12 Dec`, etc., in local timezone):
  - `ArticleDelegate` paints `DateHeaderRow` as a compact 26 px section bar.
  - Keyboard `j`/`k` and `Up`/`Down` navigation automatically skip `DateHeaderRow` indices.
  - A lightweight `StickyHeaderOverlay : QWidget` parented to `articleListView_->viewport()` tracks `indexAt(QPoint(0, 0))` on `verticalScrollBar()->valueChanged`, painting the active group's header pinned at `y = 0` and sliding upward smoothly when the next `DateHeaderRow` reaches `y < headerHeight`.
  - When delta patching inserts/removes articles, empty date groups are automatically pruned and newly needed date headers inserted.

---

## 4. `ReaderView` & Async `ImageCache` (`src/ui/reader_view.*`, `src/services/image_cache.*`)

### 4.1 Asynchronous `QTextBrowser::loadResource` (Solves C4)

`QTextBrowser::loadResource(int type, const QUrl& name)` executes **synchronously** on the UI thread. To keep 60 fps responsiveness:

```mermaid
sequenceDiagram
    participant TB as QTextBrowser (UI)
    participant RD as ReaderImageDecoder (UI, IIconDecoder)
    participant IC as ImageCache (Service, bytes only)
    participant NET as HttpFetcher (Interactive Lane)

    TB->>RD: document needs image url
    RD->>IC: tryGetCachedBytes(url) [RAM LRU -> Disk LRU]
    alt Bytes cached
        IC-->>RD: QByteArray
    else Cache miss
        RD-->>TB: placeholder QPixmap (cached once)
        RD->>NET: fetch(url, Interactive, maxBytes=5MB)
        NET-->>IC: QByteArray -> store bytes, no decode (D-004)
        IC-->>RD: imageBytesReady(url)
    end
    RD->>RD: decode + clamp max 1600px (QImageReader, UI thread)
    RD-->>TB: document()->addResource(ImageResource, url, img) + viewport relayout
```

- **`ImageCache` limits:** 32 MB RAM LRU of encoded bytes (`QCache<QUrl, QByteArray>`) + 200 MB disk LRU (`~/Library/Caches/Tide/images/<sha256>.cache`, configurable in Preferences). Evicts least-recently-used files on startup and whenever quota is exceeded. **D-004:** the cache is Gui-free and stores bytes; `QImage`/`QImageReader`/`QPixmap` never leave `tide_ui`, which is why `tide_services` can hold it and `tide_tests` links no QtGui.
- **Stale callback guard:** Each displayed article has a monotonic `renderGeneration_`; if the user switches articles before an image finishes downloading, `imageReady` still populates disk/RAM cache but skips touching the new document.
- **External links:** `setOpenLinks(false)` + connect `anchorClicked`: validate scheme is `http`, `https`, or `mailto`, then open via `QDesktopServices::openUrl(url)`. Non-allowlisted schemes are silently ignored and logged.

### 4.2 Dynamic Dark/Light Theme & Typography

- Listen to `QGuiApplication::styleHints()->colorSchemeChanged`.
- Regenerate reader stylesheet tokens (`--bg`, `--fg`, `--muted`, `--link`, `--quote-border`, `--code-bg`) from active theme (`System`, `Light`, `Dark`, `Sepia`) plus user reader settings (`font_family`, `font_size_px` 12–28, `line_height` 1.2–2.0, `max_width_px` 560–1000).
- Re-render current article instantaneously on theme or typography change.

### 4.3 Integrated Reader Panels
- **Header action bar:** Toggle Read (`m`), Star (`s`), Original / Full Extracted toggle (`e`), Tag picker (`t`), Notes drawer (`n`), Listen TTS (`l`), AI Summary / Translate dropdown (hidden completely when `ai.enabled == false`), Share / Webhook menu, Open in Browser (`o`).
- **Notes drawer:** Collapsible bottom editor autosaving `article.note` after 600 ms debounce into SQLite (automatically indexed by `article_fts`).
- **TTS playback bar:** Play/Pause, Stop, Speed (`0.75×`–`2.5×`), Voice picker; drives `SpeechBridge` over `article.contentText`.

---

## 5. `UndoManager` & Explicit Read State (`src/services/undo_manager.*`)

- Opening an article marks it read immediately (`is_read = 1, read_at = now`) and records a single-article undo entry (`⌘Z`). Read state is always an explicit, undoable action.
- Scrolling, hovering, prefetching, or restoring a window **never** marks articles read. Only opening an article, an explicit `m`/Mark Read command, "Mark All Read", or a rule action changes `is_read`.
- **"Mark All Read"** (scoped to current view: Feed, Folder, Tag, Search, Unread, All) executes atomic `UPDATE ... RETURNING id` and pops a non-blocking **10-second Undo toast** at the bottom of the article list ("Marked 42 articles read · Undo"). Clicking Undo restores exact `is_read = 0, read_at = NULL` for those IDs without affecting newly ingested articles.
- Reading a primary article whose duplicates are collapsed marks the siblings read as well, but only when `reading.mark_duplicates_read` is `true`; the same 10-second undo restores them all.

---

## 6. Command Registry & Keyboard Shortcuts (`src/ui/command_registry.*`)

All shortcuts are registered as named `QAction` commands (visible in menus, remappable in `Preferences → Shortcuts`):

| Action | Default Shortcut | Behavior |
|---|---|---|
| Next / Previous Article | `j` / `k` (or `↓` / `↑`) | Moves selection (skipping date headers) |
| Page Down / Up in Reader | `Space` / `Shift+Space` | Scrolls reader; at bottom, optionally advances to next unread |
| Toggle Read / Unread | `m` | Flips read state (undoable) |
| Toggle Star | `s` | Flips starred state |
| Open Original in Browser | `o` / `Return` | Opens `article.url` via scheme-checked `QDesktopServices` |
| Toggle Full-Text Extract | `e` | Triggers/toggles `extracted_html` vs `content_html` |
| Toggle Notes Drawer | `n` | Focuses article note editor |
| Toggle Tags Popover | `t` | Assign/remove tags on selected article |
| Listen (TTS) | `l` | Starts/pauses `AVSpeechSynthesizer` |
| Focus Search Bar | `/` or `⌘F` | Focuses search box; `Esc` clears/returns to list |
| Refresh Current / All | `r` / `⌘R` | Force-refreshes selected feed or all due feeds |
| Mark Current View Read | `Shift+A` | Marks view read with 10 s undo toast |
| Undo Read Action | `⌘Z` | Undoes last mark-read / mark-all-read |
| Add Feed / Import OPML | `⌘N` / `⌘I` | Opens `AddFeedDialog` / file picker |
| Smart Views 1–6 | `1`–`6` | Jumps to All, Unread, Today, Starred, Briefing, Dashboard |

---

## 7. Dialogs & Settings Schema (`src/services/settings_store.*`)

### 7.1 Dialogs
- **`AddFeedDialog`:** Paste feed or website URL (triggers `FeedFinder`), choose folder, pick poll interval override, or switch tab to **Source Adapter** (YouTube, Mastodon, Bluesky, Telegram, Google News, HTML Scrape, IMAP) or **Import OPML**.
- **`ImportReportDialog`:** Shows imported / skipped duplicate / failed counts with per-URL failure reasons and "Retry Failed".
- **`FeedDiagnosticsDialog`:** Shows `url`, `url_key`, `etag`, `last_modified`, `next_fetch_at`, `error_count`, recent 50 rows from `fetch_log`, permanent-redirect conflict resolution, "Reset Errors & Fetch Now", and "Disable/Enable".
- **`RulesEditorDialog`:** Visual builder for ordered rules (scope: All/Folder/Feed, All/Any condition tree, actions, "Test Rule Against Recent 50 Articles" live preview).
- **`PreferencesDialog`:** Tabs for *General*, *Reading & Theme*, *Notifications*, *Network & Retention*, *Shortcuts*, *Integrations & Publish*, *AI (Opt-in)*, *Sync (Optional)*, *Advanced (Logs, Backup Now, Rebuild Search Index)*.

### 7.2 Settings Schema (`setting` table + reactive signals)

All portable app preferences live in SQLite `setting(key, value)` (JSON-encoded typed values) with an in-memory cache in `SettingsStore` emitting `settingChanged(key, value)`; window geometry/splitter state lives in `QSettings` (`NSUserDefaults`):

| Key | Type | Default | Consumers |
|---|---|---|---|
| `polling.default_interval_min` | int (1–1440) | `30` | `FetchScheduler` |
| `polling.pause_on_lock_idle` | bool | `true` | `FetchScheduler` |
| `retention.per_feed_default` | int (`0` = unlimited) | `500` | `RetentionService` |
| `retention.global_max` | int (`0` = unlimited) | `200000` | `RetentionService` |
| `retention.protect_unread_days` | int | `30` | `RetentionService` |
| `reading.theme` | enum | `"system"` | `ReaderView`, `MainWindow` |
| `reading.font_family` | string | `"-apple-system"` | `ReaderView` |
| `reading.font_size_px` | int (12–28) | `15` | `ReaderView` |
| `reading.line_height` | double (1.2–2.0) | `1.55` | `ReaderView` |
| `reading.max_width_px` | int (560–1000) | `720` | `ReaderView` |
| `reading.load_remote_images` | bool | `true` | `ReaderView`, `ImageCache` |
| `reading.auto_extract_truncated` | bool | `true` | `ContentExtractor` |
| `reading.collapse_duplicates` | bool | `true` | `ArticleListModel` |
| `reading.duplicate_window_hours` | int | `72` | `DuplicateFilter` |
| `reading.mark_duplicates_read` | bool | `false` | `ArticleListModel` — reading a collapsed primary also marks its duplicates read |
| `cache.image_max_mb` | int | `200` | `ImageCache` |
| `notifications.enabled` | bool | `true` | `NotificationService` |
| `notifications.quiet_hours_enabled` | bool | `false` | `NotificationService` |
| `notifications.quiet_start` / `quiet_end` | `"HH:MM"` | `"22:00"` / `"08:00"` | `NotificationService` |
| `notifications.dock_badge` | bool | `true` | `DockBadgeBridge` |
| `network.allow_local_feeds` | bool | `false` | `UrlGuard` |
| `ai.enabled` | bool | `false` | `AiService`, `ReaderView` (kill-switch) |
| `ai.base_url` / `ai.model` | string | `""` | `AiService` |
| `sync.backend` | enum | `"none"` | `SyncBackend` |
| `logging.level` | enum | `"info"` | `Logger` |
| `shortcuts.*` | string (portable `QKeySequence` text; `""` = unbound) | `CommandRegistry` defaults (`05 §6`) | `CommandRegistry`, `PreferencesDialog` |

`shortcuts.*` keys are one per command id (`shortcuts.mark_read`, `shortcuts.star`,
`shortcuts.open_reader`, …). A missing key falls back to the compiled-in default, and a
conflicting custom binding is rejected at save time with the conflicting command named.

---

## 8. VoiceOver & Accessibility Checklist

- Every custom widget and `QListView`/`QTreeView` item sets meaningful `Qt::AccessibleTextRole` (e.g., `"Unread, Starred, Rust Async Guide, from LWN, 2 hours ago"`) and `Qt::AccessibleDescriptionRole`.
- Logical `Tab` / `Shift+Tab` focus chain: Sidebar → Search → Article List → Reader → Notes Drawer.
- Respects macOS Reduced Motion and High Contrast system settings.
- Mandatory VoiceOver smoke test gate in M5 (navigate sidebar, open article, mark read, star, search, add feed using keyboard + VoiceOver only).

---

## 9. Acceptance Criteria

- [ ] Clicking any article displays immediately in `ReaderView` (< 50 ms) while remote images load asynchronously without blocking scrolling or typing.
- [ ] Switching macOS Dark/Light mode live-updates both Chrome QSS and `ReaderView` HTML CSS.
- [ ] "Mark All Read" undo toast accurately restores exact affected IDs within 10 seconds even when new articles arrive concurrently.
- [ ] Scrolling a 10,000-row virtualized `ArticleListView` maintains 60 fps and ≤ 500 MB total process RSS.
- [ ] Toggling `ai.enabled = false` hides all AI UI controls and disables every `AiService` code path.
