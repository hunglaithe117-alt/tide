-- Tide — v1 logical schema (design baseline)
--
-- The baseline lives in resources/migrations/001_init.sql at implementation
-- time; this file is the reviewed design reference. Timestamps are Unix epoch
-- seconds, UTC.
--
-- Connection pragmas are set by the app before any statement and outside
-- transactions: journal_mode=WAL, foreign_keys=ON, trusted_schema=ON,
-- synchronous=NORMAL, busy_timeout=5000. trusted_schema must be ON because
-- FTS5 virtual-table access from a trigger is not classified Innocuous; the
-- app asserts both it and foreign_keys at startup. All statements run on the
-- single storage thread.

PRAGMA journal_mode = WAL;
PRAGMA foreign_keys = ON;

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
    UNIQUE (parent_id, name)
);

-- SQLite treats NULLs as distinct, so the table constraint above does not
-- prevent duplicate root folders.
CREATE UNIQUE INDEX uq_folder_root ON folder (name) WHERE parent_id IS NULL;

CREATE TABLE feed (
    id                 INTEGER PRIMARY KEY,
    url                TEXT NOT NULL UNIQUE,
    url_key            TEXT NOT NULL UNIQUE,  -- canonical: lowercase host, no
                                              -- default port, no fragment
    site_url           TEXT,
    title              TEXT NOT NULL,
    description        TEXT,
    icon_url           TEXT,
    icon_blob          BLOB,
    folder_id          INTEGER REFERENCES folder(id) ON DELETE SET NULL,
    ttl_minutes        INTEGER,
    etag               TEXT,
    last_modified      TEXT,
    last_fetch_at      INTEGER,
    last_success_at    INTEGER,
    next_fetch_at      INTEGER,
    error_count        INTEGER NOT NULL DEFAULT 0,
    last_error         TEXT,
    disabled           INTEGER NOT NULL DEFAULT 0,
    notify_new         INTEGER NOT NULL DEFAULT 1,
    retention_override INTEGER,
    created_at         INTEGER NOT NULL,
    updated_at         INTEGER NOT NULL
);

CREATE INDEX idx_feed_due ON feed (next_fetch_at) WHERE disabled = 0;
CREATE INDEX idx_feed_folder ON feed (folder_id);

CREATE TABLE article (
    id             INTEGER PRIMARY KEY,
    feed_id        INTEGER NOT NULL REFERENCES feed(id) ON DELETE CASCADE,
    guid            TEXT NOT NULL,
    url             TEXT,
    title           TEXT,
    author          TEXT,
    published_at    INTEGER NOT NULL DEFAULT 0,  -- published, else fetch time
    fetched_at      INTEGER NOT NULL,
    summary         TEXT,
    content_html    TEXT,
    extracted_html  TEXT,
    content_text    TEXT,
    lang            TEXT,
    word_count      INTEGER,
    hash            TEXT NOT NULL,
    is_read         INTEGER NOT NULL DEFAULT 0,
    is_starred      INTEGER NOT NULL DEFAULT 0,
    is_hidden       INTEGER NOT NULL DEFAULT 0,
    read_at         INTEGER,
    notified_at     INTEGER,
    note            TEXT,
    UNIQUE (feed_id, guid)
);

CREATE INDEX idx_article_feed_time ON article (feed_id, published_at DESC, id DESC);
-- Keyset pagination order; stable while ingestion writes new rows.
CREATE INDEX idx_article_page ON article (published_at DESC, id DESC);
CREATE INDEX idx_article_unread ON article (published_at DESC, id DESC) WHERE is_read = 0;
CREATE INDEX idx_article_feed_unread ON article (feed_id, published_at DESC, id DESC) WHERE is_read = 0;
CREATE INDEX idx_article_starred ON article (published_at DESC, id DESC) WHERE is_starred = 1;
CREATE INDEX idx_article_hash ON article (hash);

CREATE TABLE enclosure (
    id         INTEGER PRIMARY KEY,
    article_id INTEGER NOT NULL REFERENCES article(id) ON DELETE CASCADE,
    url        TEXT NOT NULL,
    mime       TEXT,
    byte_length INTEGER,
    title      TEXT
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

CREATE INDEX idx_article_tag_tag ON article_tag (tag_id);

CREATE TABLE feed_tag (
    feed_id INTEGER NOT NULL REFERENCES feed(id) ON DELETE CASCADE,
    tag_id  INTEGER NOT NULL REFERENCES tag(id) ON DELETE CASCADE,
    PRIMARY KEY (feed_id, tag_id)
);

-- Rules: match_json/action_json are versioned JSON documents validated on
-- load; the schema stays stable as the rule grammar grows.
CREATE TABLE rule (
    id         INTEGER PRIMARY KEY,
    name       TEXT NOT NULL,
    enabled    INTEGER NOT NULL DEFAULT 1,
    scope      TEXT NOT NULL DEFAULT 'all',  -- all | folder:<id> | feed:<id>
    match_json TEXT NOT NULL,
    action_json TEXT NOT NULL,
    stop       INTEGER NOT NULL DEFAULT 0,
    position   INTEGER NOT NULL DEFAULT 0,
    created_at INTEGER NOT NULL
);

CREATE TABLE saved_search (
    id         INTEGER PRIMARY KEY,
    name       TEXT NOT NULL,
    query      TEXT NOT NULL,
    created_at INTEGER NOT NULL
);

-- Outbound integration work (webhook, Slack, Discord, ...). Drained by a
-- single worker with exponential backoff; rows are deleted after success.
CREATE TABLE outbox (
    id              INTEGER PRIMARY KEY,
    kind            TEXT NOT NULL,
    payload_json    TEXT NOT NULL,
    created_at      INTEGER NOT NULL,
    attempts        INTEGER NOT NULL DEFAULT 0,
    next_attempt_at INTEGER NOT NULL DEFAULT 0,
    last_error      TEXT
);

CREATE INDEX idx_outbox_due ON outbox (next_attempt_at);

CREATE TABLE fetch_log (
    id          INTEGER PRIMARY KEY,
    feed_id     INTEGER REFERENCES feed(id) ON DELETE CASCADE,
    started_at  INTEGER NOT NULL,
    finished_at INTEGER,
    http_status INTEGER,
    bytes       INTEGER,
    item_count  INTEGER,
    error       TEXT
);

CREATE INDEX idx_fetch_log_feed_time ON fetch_log (feed_id, started_at DESC);

CREATE TABLE setting (
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL
);

-- Full-text index over article bodies. External-content FTS5 keeps the index
-- in sync without duplicating text. The WHEN clause compares values, so a
-- re-fetch that mentions unchanged columns does not reindex. Ingest upserts
-- must use ON CONFLICT ... DO UPDATE (never INSERT OR REPLACE, which changes
-- rowids and desynchronizes the index).
CREATE VIRTUAL TABLE article_fts USING fts5 (
    title,
    content_text,
    author,
    content = 'article',
    content_rowid = 'id',
    tokenize = 'unicode61 remove_diacritics 2'
);

CREATE TRIGGER article_fts_insert AFTER INSERT ON article BEGIN
    INSERT INTO article_fts (rowid, title, content_text, author)
    VALUES (new.id, coalesce(new.title, ''), coalesce(new.content_text, ''),
            coalesce(new.author, ''));
END;

CREATE TRIGGER article_fts_delete AFTER DELETE ON article BEGIN
    INSERT INTO article_fts (article_fts, rowid, title, content_text, author)
    VALUES ('delete', old.id, coalesce(old.title, ''),
            coalesce(old.content_text, ''), coalesce(old.author, ''));
END;

CREATE TRIGGER article_fts_update AFTER UPDATE OF title, content_text, author ON article
WHEN old.title IS NOT new.title
  OR old.content_text IS NOT new.content_text
  OR old.author IS NOT new.author
BEGIN
    INSERT INTO article_fts (article_fts, rowid, title, content_text, author)
    VALUES ('delete', old.id, coalesce(old.title, ''),
            coalesce(old.content_text, ''), coalesce(old.author, ''));
    INSERT INTO article_fts (rowid, title, content_text, author)
    VALUES (new.id, coalesce(new.title, ''), coalesce(new.content_text, ''),
            coalesce(new.author, ''));
END;

INSERT INTO meta (key, value) VALUES ('schema_version', '1');
