-- 003 was edited after some databases had already applied it. Those are recorded as version 3
-- but lack the indexes the list queries name with INDEXED BY, so no page of posts loads. This
-- brings every version 3 database to the same schema, and changes nothing on an intact one.
DROP INDEX IF EXISTS idx_article_page_feed;

CREATE INDEX IF NOT EXISTS idx_article_hidden ON article (id) WHERE is_hidden = 1;

CREATE INDEX IF NOT EXISTS idx_article_has_note
    ON article (id) WHERE note IS NOT NULL AND note <> '';

CREATE INDEX IF NOT EXISTS idx_article_page_cover
    ON article (published_at DESC, id DESC, feed_id, is_read, is_starred, hash, title, author, summary)
    WHERE is_hidden = 0;

CREATE INDEX IF NOT EXISTS idx_article_feed_cover
    ON article (feed_id, published_at DESC, id DESC, is_read, is_starred, hash, title, author, summary)
    WHERE is_hidden = 0;

INSERT INTO article_fts(article_fts, rank) VALUES('automerge', 16);
