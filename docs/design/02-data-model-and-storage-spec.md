# 02 — Data Model & Storage Specification

**Parent baseline:** [docs/architecture.md](../architecture.md) · **Verified SQL baseline:** [docs/schema.sql](../schema.sql) · **Status:** Detailed Design (v1.0)

This specification defines Tide's C++ domain types, canonical URL/hash algorithms, migration runner, 2-lane priority storage engine, repository APIs, verified SQL queries, retention rules, and single-connection backup mechanism.

---

## 1. Domain & Projection Types (`src/core/types.h`)

All timestamps are **`qint64` UTC Unix epoch seconds** (`0` = unset). `QDateTime` is used only at parsing and UI formatting boundaries.

### 1.1 Lightweight List Projection vs Full Detail

To meet the **≤ 50 ms page latency** and **≤ 500 MB RAM** budgets at 200k articles, article lists NEVER load `content_html` or `content_text`:

```cpp
namespace tide {

enum class SourceKind : int {
    Rss = 0, YouTube, Mastodon, Bluesky, Telegram, GoogleNews, HtmlScrape, Imap
};

enum class ExtractStatus : int {
    NotAttempted = 0, Succeeded = 1, Failed = 2, Skipped = 3
};

struct Folder {
    qint64 id = 0;
    std::optional<qint64> parentId;
    QString name;
    int position = 0;
    qint64 createdAt = 0;
};

struct Tag {
    qint64 id = 0;
    QString name;
    QString color; // hex "#rrggbb" or empty
};

struct Feed {
    qint64 id = 0;
    QString url;
    QString urlKey;
    QString siteUrl;
    QString title;
    QString customTitle; // empty => display title
    QString description;
    QString iconUrl;
    QByteArray iconBlob;
    QString iconEtag;
    qint64 iconFetchedAt = 0;
    std::optional<qint64> folderId;
    int position = 0;  // Sidebar order inside the folder (D-009.4, idx_feed_folder)
    SourceKind sourceKind = SourceKind::Rss;
    QString sourceConfigJson;
    std::optional<int> ttlMinutes;
    std::optional<int> pollIntervalMinutes; // 1..1440; nullopt => global default
    QString etag;
    QString lastModified;
    qint64 lastFetchAt = 0;
    qint64 lastSuccessAt = 0;
    qint64 nextFetchAt = 0;
    int errorCount = 0;
    QString lastError;
    bool disabled = false;
    bool notifyNew = true;
    std::optional<int> retentionOverride; // nullopt => global; 0 => unlimited
    qint64 createdAt = 0;
    qint64 updatedAt = 0;

    QString displayTitle() const {
        if (!customTitle.isEmpty()) return customTitle;
        return title.isEmpty() ? url : title;
    }
};

// Lightweight projection for virtualized QListView (~300 bytes/row)
struct ArticleListItem {
    qint64 id = 0;
    qint64 feedId = 0;
    QString feedTitle;
    QString title;
    QString excerpt;        // <= 240 chars derived from summary/content_text
    QString author;
    QString hash;           // for duplicate grouping
    qint64 publishedAt = 0;
    bool isRead = false;
    bool isStarred = false;
    bool hasNote = false;
    bool hasEnclosure = false;
    bool hasTags = false;   // at least one tag; list rows never load tag names
    int duplicateCount = 0; // populated when duplicate filter is active
    QString searchSnippet;  // populated only for FTS5 search queries
    double searchRank = 0.0;
};

struct Enclosure {
    qint64 id = 0;
    qint64 articleId = 0;
    QString url;
    QString mime;
    qint64 byteLength = -1;
    QString title;
};

struct ArticleAiResult {
    qint64 id = 0;
    qint64 articleId = 0;
    QString kind;       // "summary" | "translation"
    QString targetLang; // "" for summary, ISO-639-1 for translation
    QString model;
    QString content;
    qint64 createdAt = 0;
};

// Full article loaded on selection in ReaderView
struct ArticleDetail {
    qint64 id = 0;
    qint64 feedId = 0;
    QString guid;
    QString url;
    QString title;
    QString author;
    qint64 publishedAt = 0;
    qint64 fetchedAt = 0;
    QString summary;
    QString contentHtml;
    QString extractedHtml;
    ExtractStatus extractStatus = ExtractStatus::NotAttempted;
    qint64 extractedAt = 0;
    QString contentText;
    QString lang;
    int wordCount = 0;
    QString hash;
    bool isRead = false;
    bool isStarred = false;
    bool isHidden = false;
    qint64 readAt = 0;
    qint64 notifiedAt = 0;
    QString note;
    QVector<Enclosure> enclosures;
    QVector<Tag> tags;
    QVector<ArticleAiResult> aiResults;
};

} // namespace tide
```

---

## 2. Canonical URL (`url_key`) & Content Hash Algorithms

### 2.1 `core::canonicalUrlKey(const QString& rawUrl)`

Used as `feed.url_key` (`UNIQUE`) and in GUID fallback hashing:
1. Trim whitespace; parse with `QUrl(trimmed, QUrl::StrictMode)` (fallback to `QUrl::fromUserInput` ONLY in UI input dialogs, never on feed XML URLs).
2. Require scheme `http` or `https` (lowercase scheme).
3. Lowercase host and convert Unicode IDN to ASCII punycode (`QUrl::toAce`).
4. Strip default ports (`http:80`, `https:443`).
5. Strip `#fragment`.
6. Normalize path: collapse empty path to `/`; remove trailing `/` for non-root paths (`/feed/` → `/feed`); resolve `.` and `..` segments.
7. Query string: strip known tracking parameters (`utm_*`, `fbclid`, `gclid`, `mc_cid`, `mc_eid`, `ref_src`); sort remaining query pairs lexicographically by `(key, value)` for deterministic equality.
8. Serialize with `QUrl::FullyEncoded`.

### 2.2 `core::articleDuplicateHash(const QString& title, const QString& plainText)`

Used in `article.hash` for cross-feed duplicate detection:
1. Normalize `title`: lowercase, NFKC Unicode normalization, collapse whitespace to single ASCII space, strip leading/trailing punctuation.
2. Normalize first 512 Unicode characters of `plainText`: lowercase, NFKC, collapse whitespace.
3. Compute `SHA-256(normTitle + "\n" + normBodyPrefix)` as lowercase hex (64 chars).

---

## 3. Schema & Migration Runner (`src/storage/migration_runner.*`)

### 3.1 Connection Pragmas (Outside Transactions)

Executed in `Database::open()` immediately after `sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, nullptr)` (safe with `NOMUTEX` because ADR-004 guarantees strictly single-thread access):

1. If fresh database (`sqlite_master` empty), run `PRAGMA auto_vacuum = INCREMENTAL;` BEFORE creating any tables.
2. Run:
   - `PRAGMA journal_mode = WAL;`
   - `PRAGMA synchronous = NORMAL;`
   - `PRAGMA busy_timeout = 5000;`
   - `PRAGMA foreign_keys = ON;`
   - `PRAGMA trusted_schema = ON;`
   - `PRAGMA temp_store = MEMORY;`
   - `PRAGMA cache_size = -32000;`
3. Assert via `SELECT`/`PRAGMA` readback that `ENABLE_FTS5 == 1`, `foreign_keys == 1`, and `trusted_schema == 1`.

### 3.2 Atomic Migration Protocol

- Migration files live in `resources/migrations/` named `NNN_description.sql` (starting with `001_init.sql`, matching [docs/schema.sql](../schema.sql)).
- **Rule:** Migration SQL files MUST NOT contain connection `PRAGMA` statements.
- Runner reads `schema_version` from `meta` (0 if `meta` does not exist).
- For each migration `v > current_version` in ascending order:
  1. `BEGIN IMMEDIATE;`
  2. Execute migration SQL statements.
  3. `INSERT OR REPLACE INTO meta(key, value) VALUES('schema_version', ?);`
  4. `COMMIT;` (on any error: `ROLLBACK;` and return fatal startup error without partial state).
- If `current_version > kMaxSupportedSchemaVersion`, refuse to open with a clear downgrade warning.

---

## 4. Two-Lane Priority Storage Engine (`src/storage/database_thread.*`)

### 4.1 Concurrency & Async Contract

`Database` lives exclusively on a dedicated `QThread` (`StorageThread`). No other thread holds a `sqlite3*`.

To prevent background OPML imports or retention batches from blowing the **≤ 50 ms UI latency budget**, `StorageEngine` uses a **two-lane priority command queue**:

```cpp
enum class StoragePriority {
    Interactive, // UI page loads, article detail, search, mark read/star, undo, add feed
    Background   // Scheduler ingest, retention prune, fetch_log prune, sync, backup chunks
};

template <typename Fn>
auto StorageEngine::submit(StoragePriority priority, Fn&& fn)
    -> QFuture<std::invoke_result_t<Fn, StorageContext&>>;
```

`StorageContext` carries the connection and the per-command delta recorder:
`struct StorageContext { Database& db; CommandDeltas& deltas; };`. A command body records
inserted/updated/removed ids through `deltas`; the engine turns them into one coalesced
`articlesInserted`/`articlesChanged`/`articlesRemoved`/`feedsChanged` signal after the command's
transaction commits, so the UI sees one signal per batch (`05 §3.1`).

**Command rule:** a command body must never wait on a future it submitted itself. The storage
loop cannot run the awaited command while it is inside one, so the wait is a deadlock. Callers
that need a synchronous startup step (`SettingsStore::load`) block from their own thread.

**Scheduling rules:**
- `Interactive` queue always drains before `Background` queue.
- To prevent starvation during sustained UI activity, after 8 consecutive `Interactive` commands, 1 `Background` command executes.
- Every `submit()` returns a `QFuture<T>` backed by `QPromise<T>`. Callers attach UI continuations with `future.then(this, [this](T result) { ... })`, which automatically marshals onto `this`'s thread and auto-cancels if `this` is destroyed.
- `close()` sets an atomic `closing_ = true` flag immediately so subsequent `submit()` calls return an immediately canceled `QFuture`. It then, in this order: runs the registered cancel hooks on the storage thread (T1.6's in-flight backup, which must end its read transaction before the checkpoint); **drops queued `Background` commands and deferred `postAfter` work** (destroying their `QPromise` cancels the futures — a queued backup tick must not re-open a read transaction after the checkpoint); runs the queued `Interactive` commands to completion; finalizes prepared statements; runs `PRAGMA wal_checkpoint(TRUNCATE)`; and `sqlite3_close_v2` closes the handle.

  Dropping `Background` before the checkpoint is deliberate: an accepted-but-queued backup chunk
  would otherwise make the truncating checkpoint a silent no-op (D-008).

### 4.2 Prepared Statement Cache

`Database` caches frequently executed `sqlite3_stmt*` instances (keyed by enum `StmtId`), resetting and clearing bindings via an RAII `ScopedStmtReset` helper. All statements are finalized before `sqlite3_close_v2`.

---

## 5. Core Queries & Verified `EXPLAIN QUERY PLAN`

All 10 core queries below were verified against [docs/schema.sql](../schema.sql) with `sqlite3` (zero full-table scans):

### 5.1 Keyset Pagination (`ArticleQuery`)

`ArticleQuery` is a value object specifying:
- `Scope`: `All | Unread | Starred | Today | Feed(id) | Folder(id, recursive) | Tag(id) | Search(parsedQuery) | Digest`
- `SortOrder`: `PublishedDesc` (default) | `RelevanceAsc` (FTS5 search only)
- `Cursor`: `std::optional<KeysetCursor>` where `KeysetCursor` is either `{publishedAt, id}` or `{rank, id}`
- `bool collapseDuplicates = false;`
- `int limit = 200;`

**Global page query (next page):**
```sql
SELECT a.id, a.feed_id, COALESCE(f.custom_title, f.title) AS feed_title,
       a.title, substr(COALESCE(a.summary, a.content_text, ''), 1, 240) AS excerpt,
       a.author, a.hash, a.published_at, a.is_read, a.is_starred,
       (a.note IS NOT NULL AND a.note <> '') AS has_note,
       EXISTS(SELECT 1 FROM enclosure e WHERE e.article_id = a.id) AS has_enclosure
FROM article a
JOIN feed f ON f.id = a.feed_id
WHERE a.is_hidden = 0
  AND (a.published_at < ?1 OR (a.published_at = ?1 AND a.id < ?2))
ORDER BY a.published_at DESC, a.id DESC
LIMIT ?3;
```
Verified plan: `SEARCH article USING INDEX idx_article_page (published_at<?)`.

**Recursive folder scope** resolves descendant folder IDs using a cycle-safe recursive CTE:
```sql
WITH RECURSIVE tree(id, depth) AS (
    SELECT id, 0 FROM folder WHERE id = ?1
    UNION ALL
    SELECT f.id, t.depth + 1 FROM folder f
    JOIN tree t ON f.parent_id = t.id
    WHERE t.depth < 32
)
SELECT id FROM tree;
```

### 5.2 Unread Counts
```sql
SELECT feed_id, COUNT(*)
FROM article
WHERE is_read = 0 AND is_hidden = 0
GROUP BY feed_id;
```
Verified plan: `SCAN article USING INDEX idx_article_feed_unread`. Cached in memory (`QHash<qint64, int>`); refreshed incrementally on ingest/read/delete deltas.

### 5.3 FTS5 Search with Safe Query Escaping & Filters

`SearchQueryParser` parses user input into:
- Structured filters: `feed:<name|id>`, `folder:<name>`, `tag:<name>`, `is:unread`, `is:read`, `is:starred`, `has:note`, `after:<YYYY-MM-DD|7d|today>`, `before:<YYYY-MM-DD>`
- Free-text terms: bare tokens are double-quoted (`C++` → `"C++"`, escaping embedded `"` as `""`); quoted phrases preserved; `-term` translated to FTS5 `NOT "term"`.

**Relevance-sorted search query:**
```sql
SELECT a.id, a.feed_id, COALESCE(f.custom_title, f.title), a.title,
       snippet(article_fts, 1, '<b>', '</b>', '…', 20) AS snippet,
       a.author, a.hash, a.published_at, a.is_read, a.is_starred,
       bm25(article_fts, 5.0, 1.0, 2.0, 3.0) AS rank
FROM article_fts
JOIN article a ON a.id = article_fts.rowid
JOIN feed f ON f.id = a.feed_id
WHERE article_fts MATCH ?1
  AND a.is_hidden = 0
  /* + optional filter predicates */
ORDER BY rank ASC, a.id DESC
LIMIT ?2 OFFSET ?3;
```
- When sorted by `Newest`, switch `ORDER BY a.published_at DESC, a.id DESC` with `(published_at, id)` keyset cursor.
- When sorted by `Relevance`, paginate via `(rank > ?cursorRank OR (rank = ?cursorRank AND a.id < ?cursorId))` or bounded offset (max 2,000 results).

### 5.4 Idempotent Article Ingest (`ON CONFLICT DO UPDATE`)

Within a single `BEGIN IMMEDIATE ... COMMIT` per feed fetch:
1. Upsert each item using `ON CONFLICT(feed_id, guid) DO UPDATE ... WHERE article.title IS NOT excluded.title OR article.content_html IS NOT excluded.content_html OR article.content_text IS NOT excluded.content_text OR article.summary IS NOT excluded.summary OR article.url IS NOT excluded.url OR article.author IS NOT excluded.author`.
2. **Never use `INSERT OR REPLACE`** (changes `rowid` and corrupts external-content `article_fts`).
3. Distinguish inserted vs updated IDs (`RETURNING id, (fetched_at = ?now AND read_at IS NULL)`) and emit `IngestDelta{insertedIds, updatedIds, removedIds}` after commit.
4. Update `feed` (`etag`, `last_modified`, `last_fetch_at`, `last_success_at`, `next_fetch_at`, `error_count = 0`, `last_error = NULL`, `title` — NEVER touching `custom_title`).
5. Insert 1 row into `fetch_log`.

### 5.5 Atomic 10-Second Undo for Mark Read / Mark All Read

```sql
UPDATE article
SET is_read = 1, read_at = ?1
WHERE is_read = 0 AND is_hidden = 0 /* + current view filter */
RETURNING id;
```
The returned `QVector<qint64>` is passed to `UndoManager` (expires after 10 seconds). Undoing executes `UPDATE article SET is_read = 0, read_at = NULL WHERE id IN (...)` in chunks of 500 IDs.

---

## 6. Retention & Maintenance Policies

### 6.1 Article Retention (Configurable & Unlimited-Capable)

- **Per-feed limit:** `feed.retention_override` if set, else global setting `retention.per_feed_default` (default `500`; **`0` = unlimited / never prune**).
- **Global limit:** global setting `retention.global_max` (default `200000`; **`0` = unlimited**).
- **Hard protection rules (never violated):**
  1. Never delete `is_starred = 1`.
  2. Never delete `is_read = 0 AND fetched_at > (now - 30 * 86400)` (uses `fetched_at`, not `published_at`, so backdated posts are never deleted before the user sees them).
- **Counting rule (D-014):** a limit counts **every surviving row** of the feed, protected rows
  included, so pruning targets `rows_in_feed <= limit`. When the protected rows alone exceed the
  limit, nothing is deleted. The same rule applies to `retention.global_max` across all feeds.
- **Execution:** Runs as `StoragePriority::Background` in bounded batches of 200 deletions per transaction so it never blocks UI queries; emits `articlesRemoved(ids)`.

### 6.2 `fetch_log` Pruning
Once per day (or after every 100 fetches), delete `fetch_log` rows older than 30 days OR beyond the newest 50 rows per `feed_id`.

### 6.3 Nightly Maintenance & Single-Connection Backup

Runs on idle (when screen unlocked/app active or on scheduled daily timer):
1. **FTS5 integrity check:** `INSERT INTO article_fts(article_fts) VALUES('integrity-check');` — if it fails, log critical error and run `INSERT INTO article_fts(article_fts) VALUES('rebuild');`.
2. **Incremental vacuum:** `PRAGMA incremental_vacuum(200);` then `PRAGMA optimize;`. Vacuum runs to completion before the backup starts: a backup holds an open read transaction for its whole duration, and `incremental_vacuum` cannot reclaim pages while that transaction is live.
3. **Chunked Online Backup (`sqlite3_backup_step`):**
   - Check available disk space (`QStorageInfo::bytesAvailable >= 2 * dbFileSize + 256 MB`); if insufficient, log warning and skip.
   - Open destination temp file `backups/tide-YYYYMMDD-HHMMSS.db.tmp` and run `sqlite3_backup_step(backup, 256)` in `Background`-priority timer ticks (256 pages ≈ 1 MB per tick, yielding between ticks to `Interactive` UI commands).
   - Preserves **ADR-004** (zero second connections to the live DB, zero WAL checkpoint stall).
   - Hard wall-clock cap of 120 s; on expiry cancel the backup, delete the `.tmp`, and retry at the next idle window. Shutdown cancels any in-flight backup before `PRAGMA wal_checkpoint(TRUNCATE)` (`02 §4.1`), because the backup's read transaction would otherwise make the truncating checkpoint a no-op.
   - On `SQLITE_DONE`, atomically rename `.tmp` → `.db` and prune backups older than the 3 newest snapshots.

---

## 7. Acceptance Criteria

- [ ] `docs/schema.sql` executes cleanly inside `BEGIN IMMEDIATE; ... COMMIT;` and passes `article_fts` `integrity-check` after insert, no-op update, note update, and cascade delete.
- [ ] All 10 core queries use their intended indexes under `EXPLAIN QUERY PLAN` with zero full-table scans.
- [ ] `Interactive` commands complete in ≤ 50 ms even while a 200-feed OPML ingest is active in the `Background` lane.
- [ ] Retention never deletes starred articles or unread articles fetched within 30 days, and honors `0 = unlimited`.
- [ ] Chunked online backup produces a valid, standalone SQLite database passing `PRAGMA integrity_check` without freezing the UI.
