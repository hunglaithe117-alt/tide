# Tide — architecture design (v0.1, basic)

A local-first RSS/Atom/JSON Feed reader for macOS, written in C++20 with Qt 6.
Working name: **Tide** (placeholder; rename freely, the design is name-neutral).

Status: design baseline, no implementation. Reviewed scope lives in
[feature-scope.md](feature-scope.md); the v1 database baseline is
[schema.sql](schema.sql).

---

## 1. Context

`/Applications/Feeder.app` is **feeder.co 5.4.2**, an iPadOS app (React Native,
bundle `feeder.co-ios`) running on macOS. Its subscriptions and read state live
in feeder.co's cloud account, and the free tier caps feeds at 200, polling at
30 minutes, 50 stored posts per feed, and search at the latest 25 posts.

The app cannot be "ported": the UI is JavaScript, the useful behavior sits
behind a proprietary sync API, and nothing on disk is reusable. What is
portable is the OPML export. Tide therefore **reimplements the product
locally** and imports Feeder subscriptions via OPML.

The goal is a native, single-machine reader that matches the free tier on day
one and grows to Plus/Pro reading features without any subscription.

## 2. Goals, non-goals, constraints

**Goals**

- Zero-account, zero-server reading: subscribe, organize, read, search, star,
  notify — all on local disk.
- Fast with 500 feeds / 200k articles: instant startup, virtualized lists,
  indexed search.
- Robust ingestion: conditional GET, per-host politeness, backoff, 304s,
  offline tolerance, crash-safe writes.
- Extensible feature modules: rules, tags, integrations, additional source
  adapters, optional AI — added as plugins of the core, not rewrites.

**Non-goals for v1**

- Cloud sync, team sharing, hosted newsletters, billing, mobile clients.
- Any dependency on feeder.co credentials or API.
- Cross-platform polish: macOS is the target; Qt portability is a bonus, not a
  requirement for v1.

**Constraints**

- C++20, Qt 6 (Widgets UI), macOS 13+ (Apple Silicon primary).
- Build and dependency management: **Conan 2 + CMake** (user mandate). Qt 6.12
  is a Conan dependency, consumed as ConanCenter's prebuilt macOS arm64
  package (qtbase modules only) — see §13 and ADR-007.
- Single user, single machine. Multi-device requires an optional sync adapter.
- Licensing: app can ship under any license; Qt used under LGPLv3 (dynamic
  linking, no static Qt), libxml2 MIT, lexbor Apache-2.0, SQLite public domain.

## 3. System context

```
                 ┌─────────────────────────────────────────────┐
                 │                  Tide.app                   │
                 │                                             │
  user ────────► │  Qt Widgets UI ── services ── storage       │
                 │        │              │          │          │
                 │        └── macOS bridges (notifications,    │
                 │            keychain, login item)            │
                 └───────────────┬─────────────────────────────┘
                                 │ HTTPS (feeds, images, webhooks, AI)
                                 ▼
        RSS/Atom/JSON feeds · publisher sites · optional APIs
```

No Tide backend exists. Everything that Feeder does server-side (scheduling,
dedupe, retention, search, rules) runs inside the app. Optional adapters can
talk to self-hosted services (FreshRSS for sync, an OpenAI-compatible endpoint
for AI, Slack/Discord webhooks for sharing).

## 4. Layered architecture

```
┌─────────────────────────────────────────────────────────────────────┐
│ ui/            MainWindow · Sidebar · ArticleList · Reader · dialogs│
│                QAbstractItemModel · delegates · theme · shortcuts   │
├─────────────────────────────────────────────────────────────────────┤
│ services/      FetchScheduler · IngestPipeline · SearchService ·     │
│                RuleEngine · OpmlService · NotificationService ·      │
│                OutboxWorker · PublishService · SyncBackend ·        │
│                AiService · FeedFinder                                │
├─────────────────────────────────────────────────────────────────────┤
│ core/          domain types · FeedParser · HtmlSanitizer ·           │
│                ContentExtractor · date/URL/text utilities ·          │
│                Settings schema · rule grammar                        │
├─────────────────────────────────────────────────────────────────────┤
│ storage/       Database (sqlite3) · repositories · migrations ·      │
│                FTS queries · retention · deferred command queue      │
├─────────────────────────────────────────────────────────────────────┤
│ net/           HttpFetcher (QNetworkAccessManager) · RateLimiter ·   │
│                conditional GET · response limits                     │
├─────────────────────────────────────────────────────────────────────┤
│ platform/mac/  NotificationBridge · Keychain · LoginItem · DockBadge │
└─────────────────────────────────────────────────────────────────────┘
```

**Dependency rule:** `ui → services → core → storage → net` may look downward
only. `core` must not include Qt Widgets/Network; `storage` must not include
UI; `platform` is reachable only through abstract interfaces declared in
`services` or `platform/notifications.h`. This keeps the parser, sanitizer,
rules, and query layer unit-testable without a window or a network.

## 5. Component catalog

| Component | Responsibility | Key interface |
|---|---|---|
| `HttpFetcher` | One request per feed: conditional headers, timeouts, redirect/size caps, gzip, TLS | `FetchResult fetch(const FetchRequest&)` |
| `FeedParser` | Detect RSS 0.9x/2.0, Atom 1.0, JSON Feed 1.1; normalize to `ParsedFeed` | `ParseResult parse(const QByteArray&, const HttpMeta&)` |
| `HtmlSanitizer` | Allowlist-based cleanup, URL rewriting, enforce safe schemes | `QString sanitize(const QString&, const QUrl& base)` |
| `ContentExtractor` | Readability-style main-content extraction for truncated feeds | `QString extract(const QString&, const QUrl&)` |
| `IngestPipeline` | Parse → sanitize → dedupe → extract → rules → persist → emit deltas | `IngestResult run(const FetchResult&)` |
| `FetchScheduler` | Due-feed selection, per-host serialization, jitter/backoff, manual refresh | `void tick(); void refreshFeed(qint64)` |
| `Database` | Single-writer SQLite, WAL, migrations, repositories, FTS | `QFuture<...> submit(Command)` |
| `ArticleQuery` | Smart-view/list queries, paging, unread counts | value object → SQL |
| `RuleEngine` | Ordered match/action evaluation at ingest (v2) | `QVector<Action> evaluate(Article, RuleSet)` |
| `OpmlService` | Import/export nested outlines | `ImportReport import(QIODevice&)` |
| `NotificationService` | Coalesce, throttle, quiet hours, click routing | `void enqueue(Notification)` |
| `OutboxWorker` | Reliable webhook/integration delivery with retry | `void drain()` |
| `SyncBackend` | Optional multi-device sync (Null in v1) | `void push(); void pull()` |
| `AiService` | Opt-in summaries/translation via user's endpoint | `QFuture<QString> summarize(Article)` |
| `FeedFinder` | Site-URL → feed discovery (link rel=alternate, common paths) | `QVector<QUrl> discover(QUrl site)` |

## 6. Domain model and ingestion flow

Domain types are plain structs with no Qt UI dependency:

```cpp
struct FeedMeta  { QUrl siteUrl; QString title, description, iconUrl; int ttlMinutes; };
struct ParsedItem{ QString guid, title, author, html, text; QUrl url;
                   QDateTime published; QVector<Enclosure> enclosures; };
struct ParsedFeed{ FeedMeta meta; QVector<ParsedItem> items; };

struct Article { qint64 id, feedId; QString guid, title, author, url;
                 QDateTime published, fetched; QString contentHtml, extractedHtml,
                 contentText, summary, lang; bool isRead, isStarred; };
```

Ingestion is a linear pipeline so failures have one owner:

```
scheduler tick ──► due feed (next_fetch_at, backoff)
      │
      ▼
HttpFetcher ──304──► update timestamps only, done
      │ 200/4xx/5xx
      ▼
FeedParser (libxml2 / QJsonDocument)
      ▼
normalize: resolve relative URLs, pick content:encoded, parse dates,
stable GUID (guid | atom id | sha256(canonical url) | sha256(title + author +
published)); never fetched_at
      ▼
dedupe: UNIQUE(feed_id, guid) + content hash (duplicate filter, v2)
      ▼
HtmlSanitizer ──► ContentExtractor (only when feed content is truncated, v2)
      ▼
RuleEngine (v2) ──► actions: tag, star, read, hide, notify, webhook
      ▼
storage transaction: insert articles, update feed etag/last-modified,
next_fetch_at, fetch_log  ──► emit inserted/updated IDs
      ▼
ui models + notification queue
```

A single transaction per feed fetch keeps read state and index consistent; a
crash mid-fetch leaves the previous state intact (WAL + atomic commit).

## 7. Runtime and threading model

| Thread | Owns | Rules |
|---|---|---|
| UI (main) | Widgets, item models, settings cache | Never blocks on network or DB |
| Network | `QNetworkAccessManager`, per-host rate limiting | Created in its thread; one instance, HTTP/2 pooling |
| Parse pool | `FeedParser`, sanitizer, extractor | CPU-only, no DB/UI access; bounded by `QThreadPool` |
| Storage | One `sqlite3*` connection, write queue | Serialized commands; all SQL prepared |
| Worker (outbox/AI) | Integration HTTP, AI calls | Reuses `HttpFetcher` or its own client |

Concretely:

- `HttpFetcher` lives on a dedicated `QThread`; feed jobs are queued. The
  scheduler caps global concurrency at 6 and per-host at 1, so one slow host
  cannot starve the rest.
- Parsing is dispatched to `QThreadPool` (max 4). Each parse returns a
  `ParsedFeed`, never touches SQLite.
- `Database` is a `QObject` moved to a storage `QThread`. **Every** SQL
  statement — reads included — runs there; no second connection exists, which
  removes cross-thread handle bugs and lock contention. Queries are fast
  (indexed, paged) and the UI never waits on them.
- Callbacks return to the caller's thread (queued), guarded by `QPointer`;
  `submit()` rejects new commands once a `closing` flag is set. No
  `waitForFinished()` on the UI thread: it blocks the main thread that must
  deliver the queued completion.
- Shutdown order: stop scheduler → stop outbox/AI → set `closing` (reject and
  cancel queued commands) → abort in-flight replies on the network thread →
  `parsePool.waitForDone()` → drain accepted commands → close DB. Rejecting
  first closes the window where a late parse callback submits after the drain.
  Nothing is written from destructors, and no worker holds a `Database*` past
  that point.
- UI models receive `articlesInserted(QList<qint64>)`,
  `articlesChanged(...)` and `articlesRemoved(QList<qint64>)` and patch in
  place instead of reloading the view.
- Cross-thread rules: never touch a `QNetworkReply` from another thread; issue
  `abort()` on the network thread. Parse workers receive immutable
  `shared_ptr<const QByteArray>` bodies, not copies.

SQLite settings: `journal_mode=WAL`, `synchronous=NORMAL`,
`busy_timeout=5000`, `foreign_keys=ON`, `trusted_schema=ON`,
`temp_store=MEMORY`, `cache_size=-32000` (32 MB). Set `auto_vacuum=INCREMENTAL`
once at database creation, checkpoint on idle, and run the FTS
`integrity-check` in the maintenance job. Pragmas are connection-scoped and
must run outside migration transactions.

## 8. Storage design

The v1 baseline is [schema.sql](schema.sql). Summary:

- `feed` holds subscription + fetch state (etag, last_modified, next_fetch_at,
  error_count) and one optional `folder_id` — one folder per feed, plus tags
  for many-to-many. `url_key` (canonical URL) is the subscription identity;
  normalization keeps `https://Example.com/feed/` and `https://example.com/feed`
  from duplicating.
- `article` holds content as sanitized HTML plus plain text for FTS, with
  `UNIQUE(feed_id, guid)` for idempotent ingest and `hash` for the duplicate
  filter. `is_hidden` is the seat for the later `hide` rule action.
- `article_fts` is an external-content FTS5 table. Triggers are value-guarded
  (`WHEN old.title IS NOT new.title …`), so read toggles and no-op re-fetches
  do not reindex; ingest uses `ON CONFLICT … DO UPDATE`, never
  `INSERT OR REPLACE` (a new rowid would desynchronize the index).
- List paging uses keyset pagination on `(published_at DESC, id DESC)`;
  `id` alone is not a stable sort while ingestion inserts.
- `rule`, `saved_search`, `outbox`, `fetch_log`, `setting`, `tag` complete the
  model; notes live on `article.note`.
- Migrations are numbered SQL files applied by `schema_version` in `meta`;
  each migration runs in one transaction, with connection pragmas applied
  before `BEGIN`.

**Retention.** After each successful fetch — including the first one after an
OPML import — delete articles beyond the per-feed limit (default 500; global
cap 200k rows; never delete starred articles or unread ones younger than 30
days). Prune runs in bounded batches inside the write queue until the cap holds
or no row is eligible (the age protection can make the cap temporarily
unreachable), and emits `articlesRemoved(ids)` with the other deltas.

**Unread counts.** Computed with a grouped query (partial index on
`article(feed_id) WHERE is_read = 0`) and cached per feed in memory;
invalidated by inserted/read deltas. No triggers, no count columns to corrupt.

**Search.** `SearchService` maps a query string to FTS5 `MATCH` plus optional
filters (`feed:`, `folder:`, `tag:`, `is:unread`, `is:starred`, `after:`), and
returns ranked rows with `snippet()` highlighting. Bare tokens are quoted
before `MATCH` so `C++` is searchable; all input uses bound parameters.

## 9. UI architecture

**Qt Widgets**, three panes (ADR-001):

```
┌──────────────┬───────────────────────────────┬────────────────────────┐
│ Smart views  │ Article list                  │ Reader                 │
│  All/Unread  │  [favicon] Title        time │  Title / byline / date │
│  Starred     │  excerpt…                     │  sanitized HTML body   │
│  Today       │  ● unread  ★ star             │  images on demand      │
│ Folders      │  virtualization, grouping     │  font/size/width prefs │
│  News ▸      │                               │                        │
│ Tags         │                               │                        │
└──────────────┴───────────────────────────────┴────────────────────────┘
```

- `ArticleListModel : QAbstractListModel` over a keyset page (200 rows) fetched
  from `ArticleQuery`; `canFetchMore` streams older rows by
  `(published_at, id)`, so concurrent ingestion cannot skip or duplicate rows.
  Deltas patch rows by ID. `QSortFilterProxyModel` is avoided for large sets —
  filter in SQL.
- Read state is explicit: opening an article marks it read immediately (with
  undo); scrolling alone never marks read. "Mark all read" is undoable for 10
  seconds and scoped to the current view.
- Every view has defined empty, loading, error and offline states, plus a
  "last updated" indicator in the status bar.
- `QListView` + custom delegate: title, excerpt, feed name, relative time,
  unread dot, star, favicon; grouped by day with sticky headers.
- Reader: `QTextBrowser` with injected stylesheet and a `loadResource`
  override backed by an image cache. External links open in the browser with
  scheme allowlist (`http`, `https`, `mailto`). A `ContentView` interface keeps
  a richer renderer possible later without touching services; QtWebEngine is
  not in the prebuilt Qt package, so v1 must live within `QTextBrowser`'s CSS
  subset.
- Keyboard: a command registry (`QAction` + `QShortcut`) so shortcuts are
  remappable and visible in the menu: `j/k` next/prev, `space` page, `m`
  read/unread, `s` star, `o` open in browser, `/` search, `r` refresh, `1–9`
  smart views, `⌘F` search.
- Theme: palette derived from `QStyleHints::colorScheme`; token sheet for
  spacing/typography; reader has independent font/size/line-height/measure.
- Icons are PNG/ICNS (or QPainter-drawn glyphs): the prebuilt Conan Qt package
  has no `qtsvg` module, so SVG assets are not an option in v1.
- Accessibility: standard Qt widgets, names/roles on the list and reader,
  focus order, VoiceOver smoke test before v1 release.

**Windows/dialogs:** `AddFeedDialog` (URL, paste site → discover, OPML file),
`Preferences` (general, reading, notifications, network, advanced, AI opt-in),
`RulesEditor` (v2), `ImportReport`.

## 10. Feature modules

### 10.1 Scheduling and fetching

- Wake every 15 s; select due feeds (`next_fetch_at <= now`, not disabled),
  ordered by oldest due, cap 6 concurrent, one request per host.
- Default interval: 30 min; per-feed override 1–1440 min. The feed's `<ttl>` is
  a publisher hint, so the effective interval is `max(user interval, ttl)`.
- Conditional GET: send `If-None-Match` / `If-Modified-Since`; 304 updates
  `last_fetch_at` and reschedules.
- Backoff on network/5xx/parse errors: 5 m → 10 m → 30 m → 2 h → 6 h cap, ±20 %
  jitter; honor `Retry-After` on 429/503. 4xx (except 429) disables after 3
  strikes but keeps the feed visible with an error badge; manual refresh
  clears the strikes.
- Limits: QNAM negotiates and transparently decodes gzip/deflate (brotli only
  if Qt was built with it; the Conan package enables brotli). Do **not** set
  `Accept-Encoding` by hand — that disables auto-decoding. `setTransferTimeout`
  is an inactivity timeout, so a per-feed `QTimer` plus `abort()` enforces the
  hard 30 s deadline; `setMaximumRedirectsAllowed(5)`; the 10 MB body cap is
  enforced while reading, which also bounds decompression; one retry on
  connection reset; `User-Agent: Tide/0.1 (+local)`.
- Ingest cap: newest 300 items per fetch; OPML import is paced at 20 feeds per
  batch so a 200-feed import cannot stampede the network or the write queue.
- Sleep/App Nap: no polling when the screen is locked and no user activity for
  10 min; catch up on wake with a bounded batch.

### 10.2 Parsing and normalization

- Sniff by content type and first non-space byte (`<` vs `{`).
- XML with libxml2: `XML_PARSE_NONET | XML_PARSE_COMPACT | XML_PARSE_RECOVER`,
  **no** `NOENT`/`DTDLOAD`; reject documents with external entity declarations,
  cap entity amplification (libxml2 ≥ 2.13 amplitude limit) and input size.
- Namespaces: RSS 1.0 (`rdf`, `dc`), RSS 2.0 (`content:encoded`, `media:*`),
  Atom (`xml:base`, `xhtml` content), JSON Feed attachments.
- Dates: RFC 822/1123, RFC 3339, ISO 8601 plus a small fallback table; missing
  dates are stored as fetch time (`published_at` is NOT NULL, so keyset paging
  never sees NULL), but the GUID fallback never uses fetch time — a poll with
  a stable body must produce identical GUIDs.
- HTML content is always passed through `HtmlSanitizer`; plain text is derived
  for search and previews.
- Feed autodiscovery for pasted site URLs runs in a worker: fetch HTML
  (≤ 2 MB), inspect `<link rel="alternate">`, then probe `/feed`, `/rss.xml`,
  `/atom.xml`, `/index.xml`; a candidate is accepted only if it parses.

### 10.3 HTML safety and article extraction

Allowlist tags: `p br a img figure figcaption strong em b i u s blockquote pre
code ul ol li h1–h6 table thead tbody tr td th hr span sub sup video audio
source picture`. Allowed attributes: `href src srcset alt title width height
colspan rowspan`. Everything else is dropped; `script/style/iframe/object/
embed/form/input` are removed with their content. URLs must be `http(s)` or
relative (resolved against the article base); `javascript:`, `data:` (except
small inline images in v2), and `file:` are dropped. Links get
`rel="noopener noreferrer"`. Attribute values are re-escaped on serialization.
Reader rendering is `QTextBrowser`, which implements only part of CSS 2.1:
`figure/picture/table` may degrade, so widths/heights are clamped, `srcset`
candidates are validated individually, and the reader CSS stays to margins,
fonts, colors and simple block layout. Remote images can be turned off.

Extraction (v2) uses the lexbor HTML5 DOM: strip non-content nodes, score
paragraph density minus link density, pick the top container, keep media and
code blocks. Extract only when the feed body is shorter than a threshold or
when the user asks; cache `extracted_html` and never overwrite the original.

### 10.4 Tags, rules, duplicate filter (v2)

Rules are ordered JSON match trees scoped to all/feed/folder:

```json
{ "all": [
    { "field": "title",   "op": "contains", "value": "release" },
    { "field": "content", "op": "matches",  "value": "(?i)\\bv?\\d+\\.\\d+" }
] }
```

Actions: `mark_read`, `star`, `tag:<name>`, `notify`, `hide` (sets
`article.is_hidden`), `webhook:<id>`, `stop`. The engine is a pure function
over `(Article, RuleSet)` and is table-driven tested. Duplicate filter: exact
`hash` matches within a time window are grouped in list queries; never delete
originals. When extraction runs, its plain text replaces `content_text` only
if the feed body was empty or truncated, so search covers extracted articles.

### 10.5 Notifications

`NotificationService` coalesces per feed ("3 new from The Verge"), throttles to
one banner per feed per 15 min, respects quiet hours, and never notifies for
rule-hidden articles. Delivery is `UNUserNotificationCenter` via an
Objective-C++ bridge (ADR-006). Clicking activates the app and opens the
article through the same router used for in-app selection; a custom URL scheme
(`tide://article/<id>`) is registered for deep links later.

### 10.6 OPML and migration

`QXmlStreamReader` (no entity expansion) for import; nested outlines map to
folders, `xmlUrl` to feeds, duplicates collapse by canonical `url_key`.
Feed URLs must be `http(s)` on add and on import. Export writes a two-level
outline with folders. Import report: imported / skipped / failed with reasons,
and a retry action.

### 10.7 Integrations and publishing (v3)

- `outbox` rows are enqueued by rules or the Share menu; `OutboxWorker` posts
  JSON to Slack/Discord/webhook endpoints with 3 retries and exponential
  backoff. Secrets in Keychain; URLs validated as `https` (optional localhost
  exception for home automation).
- Publish (Pro parity, local): export a folder/tag as RSS 2.0 + static HTML to
  a chosen directory, regenerated on change or on a timer. No hosting.

### 10.8 TTS (v2) and AI (v3, opt-in)

TTS uses the native `AVSpeechSynthesizer` through the platform bridge — the
Conan Qt package does not ship Qt TextToSpeech — and reads extracted plain
text, not raw HTML.

`AiProvider` is an OpenAI-compatible client; the user supplies base URL, model,
and key (Keychain). Summaries and translations are per-article actions with
cached results in `article.summary`/a side table; the global "no AI" switch
removes every code path.

### 10.9 Sync (optional, later)

`SyncBackend` null in v1. Documented option: FreshRSS Google Reader API for
multi-device subscriptions and read/star flags. Conflict rule: newest
`read_at` wins; articles are server-owned, subscriptions are unioned. Feeder's
own API is proprietary and out of scope.

## 11. Security and privacy

- **XML:** external entities disabled, no network access during parse,
  amplification and size limits. Regression tests include billion-laughs and
  XXE payloads.
- **HTML:** allowlist sanitizer; no JavaScript engine in the reader by default;
  links validated; remote images can be disabled (tracking-pixel control).
- **SQL:** prepared statements only; FTS query wrapped and errors surfaced.
- **Secrets:** Keychain for API keys and webhook URLs; never in the DB or logs.
- **Network:** HTTPS verification on, no downgrade; proxy from system settings;
  no telemetry, no analytics, no first-run phone-home.
- **Files:** OPML/publish paths resolved through `QFileInfo`, no traversal;
  publish is write-only to the chosen directory. The database is the only copy
  of subscriptions, so a nightly `VACUUM INTO` snapshot is kept on a separate
  idle connection (so it never stalls the storage thread) and a second app
  instance is refused via a lock file.
- **App:** hardened runtime, notarized; sandbox optional (not required for a
  directly distributed local app).

Threat model is a malicious feed: the attacker controls article HTML, URLs, and
XML. The design assumes that and trusts nothing from the network.

## 12. Performance budgets

| Scenario | Budget |
|---|---|
| Cold start to interactive | ≤ 1.5 s (last view restored) |
| Feed list with 500 feeds, unread counts | ≤ 100 ms |
| Article page (200 rows) | ≤ 50 ms |
| Scroll (10k-row list) | 60 fps |
| FTS query, 100k articles | ≤ 30 ms p95 |
| Ingest 1k items | ≤ 2 s parse+store |
| Memory, 500 feeds / 200k articles | ≤ 500 MB |
| DB size, 100k full-content articles | ~1–2 GB (sanitized HTML dominates) |

Image cache: disk LRU, 200 MB default, evict on launch and on quota.

## 13. Build, dependencies, packaging (Conan 2 + CMake)

### 13.1 Toolchain

- CMake ≥ 3.25 (4.5 installed), C++20, Ninja 1.13, AppleClang 16, macOS 13+.
- Conan 2 profile: `os=Macos`, `arch=armv8`, `compiler=apple-clang`,
  `build_type=Release/Debug`, `compiler.cppstd=20`.
- One `conanfile.py` with `CMakeDeps` + `CMakeToolchain`; CMake presets consume
  the generated toolchain. `conan install` is the only dependency step; no
  hand-installed libraries.

**Qt 6.12 is a Conan dependency.** ConanCenter publishes prebuilt macOS armv8
binaries (verified with `conan list`; 6.8.5, 6.11.3 and 6.12.1 exist). Two
package facts shape the build:

1. The recipe defaults to `shared=False`; pin `qt/*:shared=True`. LGPLv3 then
   needs only a dynamic link, with no relink artifacts to ship.
2. The prebuilt package contains **qtbase modules only** — Core, Gui, Widgets,
   Network, Sql, Concurrent, Xml. `qtsvg`, `qtspeech`, `qtmultimedia`,
   `qtwebengine` and `qtdeclarative` are disabled. That is why the design uses
   PNG/ICNS icons, `QTextBrowser`, and native macOS TTS. Enabling another
   module later means building a separate Qt package, not flipping an option.
3. The macOS binaries are built with **apple-clang 17**. This machine's CLT is
   apple-clang 16, and Conan's default compatibility plugin only bridges
   `compiler.cppstd`, not compiler versions, so an unmodified profile would
   build Qt from source. Pass 1 resolves this first — update the toolchain
   (Xcode 26 CLT), add a documented local compatibility rule (apple-clang
   16 → 17) and prove the dylibs load, or fall back to installer Qt.

`sqlite3` also needs an explicit option: ConanCenter builds it with
`enable_fts5=False` by default.

```python
# conanfile.py (sketch)
class TideConan(ConanFile):
    name, version = "tide", "0.1.0"
    settings = "os", "arch", "compiler", "build_type"
    requires = ("qt/6.12.1", "sqlite3/3.55.0", "libxml2/2.15.4",
                "lexbor/3.0.0", "spdlog/1.17.0")
    default_options = {
        "qt/*:shared": True,
        "qt/*:gui": True,
        "sqlite3/*:enable_fts5": True,   # off by default in ConanCenter
    }
    generators = ("CMakeDeps", "CMakeToolchain")
    def requirements(self):
        self.test_requires("catch2/3.16.1")
    def layout(self):
        cmake_layout(self)
```

```sh
conan lock create .
conan install . -of build -s build_type=Release --build=missing
cmake --preset conan-release
cmake --build --preset conan-release
ctest --preset conan-release
```

Commit `conan.lock` so the dependency graph is reproducible. If `conan install`
does not materialize `test_requires` for this consumer recipe, promote Catch2
to a regular `requires` entry. At startup assert FTS5
(`SELECT sqlite_compileoption_used('ENABLE_FTS5')`), `PRAGMA foreign_keys` = 1
and `PRAGMA trusted_schema` = 1, and fail loudly rather than shipping a build
where cascade and FTS triggers silently do nothing.

Conan's Qt recipe strips Qt's own CMake config and helper modules, so
`qt_standard_project_setup()`, `qt_add_executable()` and `qt_add_resources()`
are unavailable. Use plain targets with `CMAKE_AUTOMOC`/`AUTOUIC`/`AUTORCC`:
the recipe's CMake build module provides `Qt6::moc`, `Qt6::uic` and `Qt6::rcc`
imported targets pointing into `<pkg>/libexec/`, so autogen needs no extra
wiring. `user.qt:tools_directory` is the escape hatch if that regresses.

### 13.2 Source layout

```
rss-reader/
├── CMakeLists.txt          conanfile.py      CMakePresets.json
├── cmake/                  deployment + macOS bundle helpers
├── src/
│   ├── app/                main, AppController, settings wiring
│   ├── core/               model, parser, sanitizer, extractor, utils
│   ├── net/                HttpFetcher, RateLimiter
│   ├── storage/            Database, repositories, migrations, queries
│   ├── services/           scheduler, ingest, search, rules, opml, outbox...
│   ├── ui/                 windows, models, delegates, reader, theme
│   └── platform/mac/       notification/keychain/login-item bridges (.mm)
├── resources/              icons, qss, migrations/*.sql
├── tests/                  unit, integration, corpus/, fuzz/
└── docs/
```

CMake targets: `tide_core` (static, no UI), `tide_platform`, `tide_ui`,
`tide_app` (`MACOSX_BUNDLE`), `tide_tests`. UI and app link Qt Widgets; core
links only Qt Core plus libxml2/sqlite3. Because Conan's Qt config omits Qt's
helper API, the top level stays plain CMake:

```cmake
cmake_minimum_required(VERSION 3.25)
project(tide LANGUAGES CXX OBJCXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 6.12 REQUIRED COMPONENTS Core Gui Widgets Network Concurrent Xml)
find_package(SQLite3 REQUIRED)   # SQLite::SQLite3, FTS5 enabled by Conan
find_package(LibXml2 REQUIRED)   # LibXml2::LibXml2
find_package(lexbor REQUIRED)    # lexbor::lexbor_static (recipe default)
find_package(spdlog REQUIRED)    # spdlog::spdlog

add_library(tide_core STATIC ...)
target_link_libraries(tide_core PUBLIC
    Qt6::Core Qt6::Network Qt6::Concurrent SQLite::SQLite3 LibXml2::LibXml2
    lexbor::lexbor_static spdlog::spdlog)

add_executable(tide_app MACOSX_BUNDLE src/app/main.cpp ...)
target_link_libraries(tide_app PRIVATE tide_core Qt6::Widgets)
```

### 13.3 Distribution

- Conan's Qt builds as **dylibs, not frameworks** (the recipe forces
  `FEATURE_framework=OFF` on Apple). `macdeployqt` ships in the package and
  supports that layout, but plugin discovery differs from installer-Qt: run
  it, then `otool -L` the app and plugins to confirm no build paths remain.
  Dev runs get `QT_PLUGIN_PATH` from the recipe run environment.
- Bundle `platforms/libqcocoa.dylib` (component
  `Qt6::QCocoaIntegrationPlugin`) plus the image-format plugins actually used —
  **`imageformats/libqjpeg.dylib` at minimum**, since QtGui only has PNG, BMP
  and XPM built in; without it most feed images disappear.
- Pass 1 gates the deploy: `otool -L` clean, launch from the `.app`, open an
  article. If `macdeployqt` misbehaves on Conan dylibs, fall back to
  `install_name_tool` + CMake's `BundleUtilities`.
- Set `@executable_path/../Frameworks` rpath; sign with Developer ID +
  hardened runtime; notarize with `notarytool`; staple the ticket.
- `Info.plist`: bundle id, `LSMinimumSystemVersion` 13.0, URL scheme `tide://`.
  Updates: Sparkle or a self-hosted appcast later.
- Crash reporting: none by default.

## 14. Testing strategy

- **Unit (Catch2):** parser corpus (RSS 0.91/2.0, Atom, JSON Feed, malformed,
  XXE, huge dates, CDATA, namespaces), sanitizer golden files, date parsing,
  rule engine truth tables, OPML round-trip, query builder.
- **Integration (Catch2 + temp DB):** migrations from empty, ingest idempotency
  (same feed twice → no duplicates, no FTS rewrite), retention, FTS search,
  trigger integrity after insert/update/delete/cascade (`integrity-check`),
  root-folder uniqueness, keyset paging while rows are inserted, transaction
  rollback on crash simulation.
- **Network:** local `QTcpServer` fixture serving fixtures with ETag/304,
  gzip, redirects, timeouts, 429 — no live internet in CI.
- **UI smoke (QtTest):** launch, add feed against local server, read, star,
  search, OPML import, quit. One screenshot-based visual check per pass.
- **Fuzz:** `libFuzzer` targets for XML/JSON parsing and the sanitizer; run in
  a nightly job, not per-commit.

## 15. Delivery passes

| Pass | Outcome | Exit criteria |
|---|---|---|
| 0 | Architecture + scope + schema (this) | Reviewed docs, decisions agreed |
| 1 | Vertical slice | Conan Qt/AUTOMOC spike launches an empty app (including the apple-clang 16/17 decision); add feed by URL, fetch/parse/store with item cap + prune, list + reader, unread, OPML import; local-server integration test and `.app` launch smoke green |
| 2 | Daily-driver reading | Folders/tags, search, star/save, notifications (after a real bundle id), background scheduler + backoff, themes, shortcuts, 500-feed perf pass |
| 3 | Power features | Rules/filters, duplicate filter, extraction, digest view, per-feed overrides, TTS |
| 4a | Sources | YouTube/Mastodon/Bluesky/Google News/HTML scrape/IMAP adapters |
| 4b | Output | Outbox integrations, static publish, optional AI |
| 5 | Hardening | Fuzz clean, 200k-article perf, accessibility, notarized release, migration dry-run from Feeder OPML |

## 16. Decision log

**ADR-001 — Qt Widgets, not QML.** Data-dense desktop UI, native menus,
`QListView` virtualization, accessibility, and smaller deployment compete
directly with QML's animation strength. Revisit only if the UI needs heavy
motion or a mobile port.

**ADR-002 — SQLite via Conan's `sqlite3`, not QtSql.** Guarantees a known
SQLite build with FTS5 (option asserted at runtime), WAL control, and no driver
indirection. QtSql adds nothing here.

**ADR-003 — libxml2 for XML, lexbor for HTML.** libxml2 is ubiquitous,
hardened, and ships with macOS; lexbor is a maintained HTML5 parser for
sanitization/extraction (gumbo is archived; libxml2's HTML parser is not
HTML5-conformant). Qt's XML stream reader is used only for OPML.

**ADR-004 — One storage thread.** All SQL runs on one connection to remove
lock contention and busy-retry code; read/write volume is far below what a
single connection handles at this scale.

**ADR-005 — Local-first, no proprietary sync.** Feeder's cloud API is
unavailable and account-bound. OPML is the migration contract; any sync is an
optional adapter.

**ADR-006 — macOS notifications through Objective-C++.** `UNUserNotificationCenter`
is the supported API; `NSUserNotification` is deprecated. The bridge is a
thin, testable boundary.

**ADR-007 — Conan 2 + CMake for everything, including Qt.** ConanCenter has
prebuilt macOS arm64 Qt 6.12.1, so no source build is needed; pin
`qt/*:shared=True` for LGPLv3 and accept the qtbase-only module set. The cost
is a lossy Qt CMake experience (no `qt_add_*` helpers) plus a toolchain
mismatch: the binaries use apple-clang 17 while this machine has 16, so the
Pass 1 spike must update CLT, add a narrow compatibility rule, or fall back to
installer Qt. Decision recorded; the spike settles it with evidence.

## 17. Risks and open questions

1. **Article extraction quality.** Readability heuristics are the hardest part
   to match; budget a dedicated pass with a real-site corpus and a manual
   quality score. Fallback: show the feed body with a "load full article" link.
2. **Conan Qt packaging friction** (ADR-007): apple-clang 16-vs-17 mismatch,
   dylib layout, missing `qt_add_*` helpers, plugin deployment. Time-boxed
   Pass 1 spike with a documented fallback; do not let it block the vertical
   slice.
3. **Feed date/GUID chaos.** Mitigate with corpus tests and a stable fallback
   GUID; never let a bad GUID duplicate an article.
4. **HTML sanitizer bypasses.** Golden tests plus fuzzing; treat any parser
   crash as a release blocker.
5. **macOS notification permission and bundle identity.** Needs a real bundle
   id before Pass 2 notifications; unsigned dev builds may not show banners.
6. **Scope creep toward cloud features.** Team/publish/newsletter hosting stay
   out; static export is the local answer.
7. **`QTextBrowser` fidelity.** Some feed layouts will render worse than
   Feeder's WebView. Keep the sanitizer conservative and treat rendering fixes
   as a v2 backlog, not a blocker.
8. **SQLite build drift.** FTS5 and `trusted_schema` are asserted at startup
   so a future package change fails at launch, not at first search.
