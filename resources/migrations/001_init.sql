-- Tide schema migration 001_init — frozen v1.
--
-- Origin: docs/schema.sql (the source of truth). This file is that document with this header
-- prepended; scripts/verify_schema.sh asserts the two are identical below the header.
--
-- No connection pragmas belong in migration SQL (02 §3.2). Database::open() applies
-- journal_mode, synchronous, busy_timeout, foreign_keys, trusted_schema, temp_store,
-- cache_size and auto_vacuum before the migration transaction starts. auto_vacuum in
-- particular is a no-op once any table exists.
-- Tide — SQLite Logical Schema (v0.2 baseline -> resources/migrations/001_init.sql)
--
-- IMPORTANT: Connection pragmas MUST NOT appear inside migration SQL files.
-- Database::open() sets and asserts these pragmas BEFORE beginning any
-- migration transaction:
--   PRAGMA journal_mode = WAL;
--   PRAGMA synchronous = NORMAL;
--   PRAGMA busy_timeout = 5000;
--   PRAGMA foreign_keys = ON;
--   PRAGMA trusted_schema = ON;       -- required for FTS5 trigger access
--   PRAGMA temp_store = MEMORY;
--   PRAGMA cache_size = -32000;       -- 32 MB
--   PRAGMA auto_vacuum = INCREMENTAL; -- applied once on fresh DB before tables
--
-- All timestamps are Unix epoch seconds (UTC). All statements run on the
-- single storage thread (ADR-004).

CREATE TABLE meta (
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL
);

CREATE TABLE folder (
    id         INTEGER PRIMARY KEY,
    parent_id  INTEGER REFERENCES folder(id) ON DELETE CASCADE,
    name       TEXT NOT NULL COLLATE NOCASE,
    position   INTEGER NOT NULL DEFAULT 0,
    created_at INTEGER NOT NULL,
    CHECK (parent_id IS NULL OR parent_id <> id),
    UNIQUE (parent_id, name)
);

-- SQLite treats NULLs as distinct, so UNIQUE(parent_id, name) does not prevent
-- duplicate root folders.
CREATE UNIQUE INDEX uq_folder_root ON folder (name) WHERE parent_id IS NULL;
CREATE INDEX idx_folder_parent ON folder (parent_id, position);

CREATE TABLE feed (
    id                    INTEGER PRIMARY KEY,
    url                   TEXT NOT NULL,
    url_key               TEXT NOT NULL UNIQUE, -- canonical identity (see 02-data-model-and-storage-spec.md)
    site_url              TEXT,
    title                 TEXT NOT NULL,        -- publisher-provided title
    custom_title          TEXT,                 -- user-renamed title (never clobbered by ingest)
    description           TEXT,
    icon_url              TEXT,
    icon_blob             BLOB,
    icon_etag             TEXT,
    icon_fetched_at       INTEGER,
    folder_id             INTEGER REFERENCES folder(id) ON DELETE SET NULL,
    source_kind           TEXT NOT NULL DEFAULT 'rss'
                          CHECK (source_kind IN (
                              'rss', 'youtube', 'mastodon', 'bluesky',
                              'telegram', 'google_news', 'html_scrape', 'imap'
                          )),
    source_config_json    TEXT,                 -- non-secret adapter config (secrets live in Keychain)
    ttl_minutes           INTEGER,              -- publisher <ttl> hint
    poll_interval_minutes INTEGER CHECK (poll_interval_minutes IS NULL OR (poll_interval_minutes BETWEEN 1 AND 1440)),
    etag                  TEXT,
    last_modified         TEXT,
    last_fetch_at         INTEGER,
    last_success_at       INTEGER,
    next_fetch_at         INTEGER NOT NULL DEFAULT 0,
    error_count           INTEGER NOT NULL DEFAULT 0,
    last_error            TEXT,
    disabled              INTEGER NOT NULL DEFAULT 0 CHECK (disabled IN (0, 1)),
    notify_new            INTEGER NOT NULL DEFAULT 1 CHECK (notify_new IN (0, 1)),
    retention_override    INTEGER CHECK (retention_override IS NULL OR retention_override >= 0), -- 0 = unlimited
    position              INTEGER NOT NULL DEFAULT 0, -- user order inside folder_id
    created_at            INTEGER NOT NULL,
    updated_at            INTEGER NOT NULL
);

CREATE INDEX idx_feed_due ON feed (next_fetch_at) WHERE disabled = 0;
CREATE INDEX idx_feed_folder ON feed (folder_id, position);

CREATE TABLE article (
    id             INTEGER PRIMARY KEY,
    feed_id        INTEGER NOT NULL REFERENCES feed(id) ON DELETE CASCADE,
    guid           TEXT NOT NULL,
    url            TEXT,
    title          TEXT,
    author         TEXT,
    published_at   INTEGER NOT NULL DEFAULT 0, -- parsed date, else fetch time (never NULL)
    fetched_at     INTEGER NOT NULL,           -- ingest time (used for 30-day unread protection)
    summary        TEXT,                       -- publisher excerpt/description (NOT AI summary)
    content_html   TEXT,                       -- sanitized original feed HTML
    extracted_html TEXT,                       -- sanitized full-page extracted HTML
    extract_status INTEGER NOT NULL DEFAULT 0 CHECK (extract_status IN (0, 1, 2, 3)), -- 0=none,1=ok,2=failed,3=skipped
    extracted_at   INTEGER,
    content_text   TEXT,                       -- plain text for FTS5 and TTS
    lang           TEXT,
    word_count     INTEGER NOT NULL DEFAULT 0,
    hash           TEXT NOT NULL,              -- normalized duplicate-detection hash
    is_read        INTEGER NOT NULL DEFAULT 0 CHECK (is_read IN (0, 1)),
    is_starred     INTEGER NOT NULL DEFAULT 0 CHECK (is_starred IN (0, 1)),
    is_hidden      INTEGER NOT NULL DEFAULT 0 CHECK (is_hidden IN (0, 1)),
    read_at        INTEGER,
    notified_at    INTEGER,
    note           TEXT,                       -- user markdown/plain annotation
    UNIQUE (feed_id, guid)
);

-- Primary list & keyset pagination indexes (exclude rule-hidden rows)
CREATE INDEX idx_article_page
    ON article (published_at DESC, id DESC) WHERE is_hidden = 0;
CREATE INDEX idx_article_feed_time
    ON article (feed_id, published_at DESC, id DESC) WHERE is_hidden = 0;
CREATE INDEX idx_article_unread
    ON article (published_at DESC, id DESC) WHERE is_read = 0 AND is_hidden = 0;
CREATE INDEX idx_article_feed_unread
    ON article (feed_id, published_at DESC, id DESC) WHERE is_read = 0 AND is_hidden = 0;
-- is_hidden is part of the predicate: a rule-hidden starred article is not in the Starred view,
-- and a two-column index that includes it forces a row filter on every starred page.
CREATE INDEX idx_article_starred
    ON article (published_at DESC, id DESC) WHERE is_starred = 1 AND is_hidden = 0;
CREATE INDEX idx_article_hash_time
    ON article (hash, published_at DESC, id DESC) WHERE is_hidden = 0;

-- Retention pruning indexes (never touch starred rows)
CREATE INDEX idx_article_retention_feed
    ON article (feed_id, published_at ASC, id ASC) WHERE is_starred = 0;
CREATE INDEX idx_article_retention_global
    ON article (published_at ASC, id ASC) WHERE is_starred = 0;

-- Dedicated side table for opt-in BYO-key AI outputs (keeps article.summary clean)
CREATE TABLE article_ai (
    id          INTEGER PRIMARY KEY,
    article_id  INTEGER NOT NULL REFERENCES article(id) ON DELETE CASCADE,
    kind        TEXT NOT NULL CHECK (kind IN ('summary', 'translation')),
    target_lang TEXT NOT NULL DEFAULT '',
    model       TEXT NOT NULL,
    content     TEXT NOT NULL,
    created_at  INTEGER NOT NULL,
    UNIQUE (article_id, kind, target_lang)
);

CREATE INDEX idx_article_ai_article ON article_ai (article_id);

CREATE TABLE enclosure (
    id          INTEGER PRIMARY KEY,
    article_id  INTEGER NOT NULL REFERENCES article(id) ON DELETE CASCADE,
    url         TEXT NOT NULL,
    mime        TEXT,
    byte_length INTEGER,
    title       TEXT,
    -- Re-ingesting an item must not duplicate its enclosures; ingest replaces the set per
    -- article with INSERT ... ON CONFLICT DO UPDATE keyed on this pair.
    UNIQUE (article_id, url)
);

CREATE INDEX idx_enclosure_article ON enclosure (article_id);

CREATE TABLE tag (
    id    INTEGER PRIMARY KEY,
    name  TEXT NOT NULL COLLATE NOCASE UNIQUE,
    color TEXT
);

CREATE TABLE article_tag (
    article_id INTEGER NOT NULL REFERENCES article(id) ON DELETE CASCADE,
    tag_id     INTEGER NOT NULL REFERENCES tag(id) ON DELETE CASCADE,
    PRIMARY KEY (article_id, tag_id)
);

CREATE INDEX idx_article_tag_tag ON article_tag (tag_id, article_id);

CREATE TABLE feed_tag (
    feed_id INTEGER NOT NULL REFERENCES feed(id) ON DELETE CASCADE,
    tag_id  INTEGER NOT NULL REFERENCES tag(id) ON DELETE CASCADE,
    PRIMARY KEY (feed_id, tag_id)
);

CREATE INDEX idx_feed_tag_tag ON feed_tag (tag_id, feed_id);

-- Rules: typed foreign keys prevent dangling folder/feed scopes on deletion.
CREATE TABLE rule (
    id              INTEGER PRIMARY KEY,
    name            TEXT NOT NULL,
    enabled         INTEGER NOT NULL DEFAULT 1 CHECK (enabled IN (0, 1)),
    scope_type      TEXT NOT NULL DEFAULT 'all' CHECK (scope_type IN ('all', 'folder', 'feed')),
    -- Scoped rules die with their folder/feed (ON DELETE CASCADE). The UI must count the
    -- rules attached to a folder and name that count before the user confirms the delete.
    scope_folder_id INTEGER REFERENCES folder(id) ON DELETE CASCADE,
    scope_feed_id   INTEGER REFERENCES feed(id) ON DELETE CASCADE,
    match_json      TEXT NOT NULL,
    action_json     TEXT NOT NULL,
    stop            INTEGER NOT NULL DEFAULT 0 CHECK (stop IN (0, 1)),
    position        INTEGER NOT NULL DEFAULT 0,
    created_at      INTEGER NOT NULL,
    CHECK (
        (scope_type = 'all'    AND scope_folder_id IS NULL     AND scope_feed_id IS NULL) OR
        (scope_type = 'folder' AND scope_folder_id IS NOT NULL AND scope_feed_id IS NULL) OR
        (scope_type = 'feed'   AND scope_folder_id IS NULL     AND scope_feed_id IS NOT NULL)
    )
);

CREATE INDEX idx_rule_enabled_pos ON rule (position ASC, id ASC) WHERE enabled = 1;

CREATE TABLE saved_search (
    id         INTEGER PRIMARY KEY,
    name       TEXT NOT NULL UNIQUE COLLATE NOCASE,
    query      TEXT NOT NULL,
    position   INTEGER NOT NULL DEFAULT 0,
    created_at INTEGER NOT NULL
);

-- Local customizable dashboard widgets (unlimited, zero paywall)
CREATE TABLE dashboard_widget (
    id          INTEGER PRIMARY KEY,
    kind        TEXT NOT NULL CHECK (kind IN ('feed', 'folder', 'tag', 'saved_search', 'smart_view')),
    title       TEXT NOT NULL,
    config_json TEXT NOT NULL,
    position    INTEGER NOT NULL DEFAULT 0,
    column_span INTEGER NOT NULL DEFAULT 1 CHECK (column_span BETWEEN 1 AND 3),
    max_items   INTEGER NOT NULL DEFAULT 10 CHECK (max_items BETWEEN 1 AND 100),
    created_at  INTEGER NOT NULL
);

-- Local static RSS 2.0 + HTML publishing targets
CREATE TABLE publish_target (
    id                INTEGER PRIMARY KEY,
    name              TEXT NOT NULL UNIQUE COLLATE NOCASE,
    source_kind       TEXT NOT NULL CHECK (source_kind IN ('folder', 'tag', 'saved_search', 'all')),
    source_id         INTEGER,
    output_dir        TEXT NOT NULL,
    format            TEXT NOT NULL DEFAULT 'both' CHECK (format IN ('rss', 'html', 'both')),
    refresh_mode      TEXT NOT NULL DEFAULT 'on_change' CHECK (refresh_mode IN ('on_change', 'timer', 'manual')),
    interval_minutes  INTEGER NOT NULL DEFAULT 30 CHECK (interval_minutes BETWEEN 1 AND 1440),
    max_items         INTEGER NOT NULL DEFAULT 100 CHECK (max_items BETWEEN 1 AND 5000),
    last_published_at INTEGER,
    last_error        TEXT,
    enabled           INTEGER NOT NULL DEFAULT 1 CHECK (enabled IN (0, 1)),
    created_at        INTEGER NOT NULL
);

-- Outbound integration queue (Slack, Discord, Teams, generic webhooks).
CREATE TABLE outbox (
    id              INTEGER PRIMARY KEY,
    kind            TEXT NOT NULL CHECK (kind IN ('slack', 'discord', 'teams', 'webhook')),
    target_key      TEXT NOT NULL, -- references Keychain secret ID (URL never stored in DB)
    payload_json    TEXT NOT NULL,
    status          TEXT NOT NULL DEFAULT 'pending' CHECK (status IN ('pending', 'dead')),
    created_at      INTEGER NOT NULL,
    attempts        INTEGER NOT NULL DEFAULT 0,
    max_attempts    INTEGER NOT NULL DEFAULT 3,
    next_attempt_at INTEGER NOT NULL DEFAULT 0,
    last_error      TEXT
);

CREATE INDEX idx_outbox_due ON outbox (next_attempt_at) WHERE status = 'pending';

-- Optional self-hosted sync state (FreshRSS / Google Reader API)
CREATE TABLE sync_state (
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL
);

-- Pending push queue for the optional FreshRSS/Google-Reader sync backend (07 §8).
-- article_id is nullable: a local feed deletion must still queue an `unsubscribe` for the
-- remote server, and by then the feed row (and its URL) is gone, so the URL is copied into
-- target_url at enqueue time. `folder` ops carry their shape in payload_json.
CREATE TABLE sync_dirty (
    id           INTEGER PRIMARY KEY,
    article_id   INTEGER REFERENCES article(id) ON DELETE CASCADE,
    op           TEXT NOT NULL CHECK (op IN (
                     'read', 'unread', 'star', 'unstar',
                     'subscribe', 'unsubscribe', 'folder'
                 )),
    target_url   TEXT,
    payload_json TEXT,
    created_at   INTEGER NOT NULL,
    CHECK (
        (op IN ('read', 'unread', 'star', 'unstar') AND article_id IS NOT NULL) OR
        (op IN ('subscribe', 'unsubscribe', 'folder')
             AND (target_url IS NOT NULL OR payload_json IS NOT NULL))
    )
);

CREATE INDEX idx_sync_dirty_article ON sync_dirty (article_id, created_at);

-- Fetch diagnostics log (pruned to last 50 rows/feed or 30 days)
CREATE TABLE fetch_log (
    id          INTEGER PRIMARY KEY,
    feed_id     INTEGER NOT NULL REFERENCES feed(id) ON DELETE CASCADE,
    started_at  INTEGER NOT NULL,
    finished_at INTEGER,
    http_status INTEGER,
    bytes       INTEGER,
    item_count  INTEGER,
    error       TEXT
);

CREATE INDEX idx_fetch_log_feed_time ON fetch_log (feed_id, started_at DESC);
CREATE INDEX idx_fetch_log_started ON fetch_log (started_at);

CREATE TABLE setting (
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL
);

-- Full-text index over article bodies and user notes.
-- External-content FTS5 avoids duplicating text; value-guarded UPDATE trigger
-- prevents reindexing on read/star toggles. Never use INSERT OR REPLACE on article.
CREATE VIRTUAL TABLE article_fts USING fts5 (
    title,
    content_text,
    author,
    note,
    content = 'article',
    content_rowid = 'id',
    tokenize = 'unicode61 remove_diacritics 2'
);

CREATE TRIGGER article_fts_insert AFTER INSERT ON article BEGIN
    INSERT INTO article_fts (rowid, title, content_text, author, note)
    VALUES (
        new.id,
        coalesce(new.title, ''),
        coalesce(new.content_text, ''),
        coalesce(new.author, ''),
        coalesce(new.note, '')
    );
END;

CREATE TRIGGER article_fts_delete AFTER DELETE ON article BEGIN
    INSERT INTO article_fts (article_fts, rowid, title, content_text, author, note)
    VALUES (
        'delete',
        old.id,
        coalesce(old.title, ''),
        coalesce(old.content_text, ''),
        coalesce(old.author, ''),
        coalesce(old.note, '')
    );
END;

CREATE TRIGGER article_fts_update AFTER UPDATE OF title, content_text, author, note ON article
WHEN old.title IS NOT new.title
  OR old.content_text IS NOT new.content_text
  OR old.author IS NOT new.author
  OR old.note IS NOT new.note
BEGIN
    INSERT INTO article_fts (article_fts, rowid, title, content_text, author, note)
    VALUES (
        'delete',
        old.id,
        coalesce(old.title, ''),
        coalesce(old.content_text, ''),
        coalesce(old.author, ''),
        coalesce(old.note, '')
    );
    INSERT INTO article_fts (rowid, title, content_text, author, note)
    VALUES (
        new.id,
        coalesce(new.title, ''),
        coalesce(new.content_text, ''),
        coalesce(new.author, ''),
        coalesce(new.note, '')
    );
END;

INSERT INTO meta (key, value) VALUES ('schema_version', '1');
