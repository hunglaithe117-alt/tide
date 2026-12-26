-- Additive performance indexes and FTS5 automerge tuning (T8.2).
-- Does not alter any v1/v2 table definition or column layout.

-- Lets FTS5 search exclude hidden rows via a tiny partial index instead of reading
-- article overflow pages for every matching row.
CREATE INDEX IF NOT EXISTS idx_article_hidden ON article (id) WHERE is_hidden = 1;

-- Lets list queries check has_note without touching article overflow pages.
CREATE INDEX IF NOT EXISTS idx_article_has_note
    ON article (id) WHERE note IS NOT NULL AND note <> '';

-- Covering indexes for list queries so date-ordered pages, unread/folder/tag scans, feed pages,
-- and keyset scrolling never chase content_html/content_text overflow pages when summary is set.
CREATE INDEX IF NOT EXISTS idx_article_page_cover
    ON article (published_at DESC, id DESC, feed_id, is_read, is_starred, hash, title, author, summary)
    WHERE is_hidden = 0;

CREATE INDEX IF NOT EXISTS idx_article_feed_cover
    ON article (feed_id, published_at DESC, id DESC, is_read, is_starred, hash, title, author, summary)
    WHERE is_hidden = 0;

-- Raise FTS5 incremental automerge threshold from 4 to 16 so batch ingests into large
-- archives do not trigger multi-hundred-MB synchronous merges on every commit.
INSERT INTO article_fts(article_fts, rank) VALUES('automerge', 16);
