-- Email and Telegram delivery, search alerts and JSON Feed output.

-- SQLite cannot alter a CHECK constraint, so the queue table is rebuilt. Nothing references it.
CREATE TABLE outbox_new (
    id              INTEGER PRIMARY KEY,
    kind            TEXT NOT NULL CHECK (kind IN (
                        'slack', 'discord', 'teams', 'webhook', 'telegram', 'email'
                    )),
    target_key      TEXT NOT NULL, -- references Keychain secret ID (secrets never stored in DB)
    payload_json    TEXT NOT NULL,
    status          TEXT NOT NULL DEFAULT 'pending' CHECK (status IN ('pending', 'dead')),
    created_at      INTEGER NOT NULL,
    attempts        INTEGER NOT NULL DEFAULT 0,
    max_attempts    INTEGER NOT NULL DEFAULT 3,
    next_attempt_at INTEGER NOT NULL DEFAULT 0,
    last_error      TEXT
);
INSERT INTO outbox_new SELECT id, kind, target_key, payload_json, status, created_at, attempts,
                              max_attempts, next_attempt_at, last_error FROM outbox;
DROP TABLE outbox;
ALTER TABLE outbox_new RENAME TO outbox;
CREATE INDEX idx_outbox_due ON outbox (next_attempt_at) WHERE status = 'pending';

-- Notify when a new article matches the search.
ALTER TABLE saved_search ADD COLUMN notify INTEGER NOT NULL DEFAULT 0 CHECK (notify IN (0, 1));

-- Also write feed.json, next to whatever `format` selects.
ALTER TABLE publish_target ADD COLUMN json_feed INTEGER NOT NULL DEFAULT 0
    CHECK (json_feed IN (0, 1));
