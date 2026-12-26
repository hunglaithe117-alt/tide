-- A feed that moved permanently to an address another feed already owns, kept until the user
-- merges or removes it, so Feed Diagnostics can offer that at any later time.
CREATE TABLE feed_redirect_conflict (
    feed_id          INTEGER PRIMARY KEY REFERENCES feed(id) ON DELETE CASCADE,
    existing_feed_id INTEGER NOT NULL REFERENCES feed(id) ON DELETE CASCADE,
    detected_at      INTEGER NOT NULL
);
CREATE INDEX idx_redirect_conflict_existing ON feed_redirect_conflict (existing_feed_id);
