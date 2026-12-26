#!/usr/bin/env bash
# Proves the schema applies and behaves as specified.
#
# Checks, in order:
#   1. the migration body is byte-identical to docs/schema.sql below its header
#   2. auto_vacuum is set on a fresh DB before tables exist (readback = 2)
#   3. the migration applies inside BEGIN IMMEDIATE ... COMMIT and sets schema_version = 1
#   4. PRAGMA integrity_check and the FTS5 `integrity-check` both pass
#   5. a duplicate (article_id, url) enclosure insert fails with UNIQUE
#   6. sync_dirty accepts an unsubscribe row with NULL article_id + target_url,
#      and rejects article ops with NULL article_id / subscription ops with no payload
#   7. deleting the feed cascades articles/enclosures, keeps the queued unsubscribe,
#      and leaves FTS5 consistent
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SCHEMA="$ROOT/docs/schema.sql"
MIGRATION="$ROOT/resources/migrations/001_init.sql"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/tide-schema.XXXXXX")"
DB="$WORK/tide.db"
trap 'rm -rf "$WORK"' EXIT

fail() { echo "verify_schema: FAIL $*" >&2; exit 1; }
ok()   { echo "verify_schema: ok   $*"; }

# 1 — the two copies cannot drift
diff <(tail -n +10 "$MIGRATION") "$SCHEMA" > /dev/null \
  || fail "migration body differs from docs/schema.sql (only the 9-line header may differ)"
ok "migration body identical to docs/schema.sql"

# Prefer a sqlite3 binary with FTS5 enabled (macOS system sqlite3 may omit FTS5; Homebrew's
# keg-only sqlite formula includes it).
SQLITE3="sqlite3"
if [ "$("$SQLITE3" :memory: "SELECT sqlite_compileoption_used('ENABLE_FTS5');" 2>/dev/null || echo 0)" != "1" ]; then
  for candidate in /opt/homebrew/opt/sqlite/bin/sqlite3 /usr/local/opt/sqlite/bin/sqlite3; do
    if [ -x "$candidate" ] && [ "$("$candidate" :memory: "SELECT sqlite_compileoption_used('ENABLE_FTS5');" 2>/dev/null || echo 0)" = "1" ]; then
      SQLITE3="$candidate"
      break
    fi
  done
fi

# Both pragmas are per-connection, and both are load-bearing here:
#   foreign_keys   — the cascade checks prove ON DELETE CASCADE actually fires
#   trusted_schema — Apple's sqlite3 defaults it OFF, and the article_fts triggers are then
#                    rejected with "unsafe use of virtual table" (the app checks it at startup)
run() {
  "$SQLITE3" -bail -cmd "PRAGMA foreign_keys = ON;" -cmd "PRAGMA trusted_schema = ON;" "$DB" "$@"
}
expect_ok()   { if ! out="$("$@" 2>&1)"; then fail "$* -> $out"; fi; }
expect_fail() {
  if out="$("$@" 2>&1)"; then fail "expected failure but succeeded: $*"; fi
  echo "$out"
}

# 2 — fresh-DB pragma, then the app's pragma set (auto_vacuum first, before any table)
run "PRAGMA auto_vacuum = INCREMENTAL;"
run "PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL; PRAGMA busy_timeout = 5000;
     PRAGMA trusted_schema = ON; PRAGMA temp_store = MEMORY;
     PRAGMA cache_size = -32000;" > /dev/null

# 3 — atomic migration
{
  echo "BEGIN IMMEDIATE;"
  echo ".read $MIGRATION"
  echo "COMMIT;"
} | "$SQLITE3" -bail "$DB" || fail "migration did not apply"

[ "$(run "SELECT value FROM meta WHERE key='schema_version';")" = "1" ] \
  || fail "schema_version is not 1"
ok "migration applied, schema_version = 1"

[ "$(run "PRAGMA auto_vacuum;")" = "2" ] || fail "auto_vacuum readback is not 2 (INCREMENTAL)"
[ "$(run "PRAGMA foreign_keys;")" = "1" ] || fail "foreign_keys readback is not 1"
[ "$(run "SELECT sqlite_compileoption_used('ENABLE_FTS5');")" = "1" ] \
  || fail "this sqlite3 has no FTS5"
ok "pragmas: auto_vacuum=2 foreign_keys=1 fts5=1"

# 4 — integrity
[ "$(run "PRAGMA integrity_check;")" = "ok" ] || fail "PRAGMA integrity_check failed"
run "INSERT INTO article_fts(article_fts) VALUES('integrity-check');" \
  || fail "FTS5 integrity-check failed"
ok "integrity_check + FTS5 integrity-check"

# seed one feed, two articles, one enclosure each
run "INSERT INTO feed (id, url, url_key, title, created_at, updated_at)
     VALUES (1, 'https://example.com/feed', 'https://example.com/feed', 'Example', 0, 0);
     INSERT INTO article (id, feed_id, guid, title, fetched_at, hash)
     VALUES (10, 1, 'g1', 'First', 0, 'h1'), (11, 1, 'g2', 'Second', 0, 'h2');
     INSERT INTO enclosure (article_id, url, mime) VALUES (10, 'https://example.com/a.mp3', 'audio/mpeg');"

# 5 — duplicate enclosure must fail
out="$(expect_fail run "INSERT INTO enclosure (article_id, url) VALUES (10, 'https://example.com/a.mp3');")"
case "$out" in
  *"UNIQUE constraint failed: enclosure.article_id, enclosure.url"*) ok "duplicate enclosure rejected" ;;
  *) fail "unexpected error for duplicate enclosure: $out" ;;
esac

# 6 — sync_dirty shape
run "INSERT INTO sync_dirty (article_id, op, target_url, created_at)
     VALUES (NULL, 'unsubscribe', 'https://example.com/feed', 0);" \
  || fail "unsubscribe with NULL article_id was rejected"
out="$(expect_fail run "INSERT INTO sync_dirty (article_id, op, created_at) VALUES (NULL, 'read', 0);")"
case "$out" in
  *"CHECK constraint failed"*) ok "read op without article_id rejected" ;;
  *) fail "unexpected error for read op: $out" ;;
esac
out="$(expect_fail run "INSERT INTO sync_dirty (article_id, op, created_at) VALUES (NULL, 'folder', 0);")"
case "$out" in
  *"CHECK constraint failed"*) ok "folder op without payload rejected" ;;
  *) fail "unexpected error for folder op: $out" ;;
esac
run "INSERT INTO sync_dirty (article_id, op, created_at) VALUES (10, 'read', 0);" \
  || fail "article read op was rejected"
ok "sync_dirty accepts article ops and payload-carrying subscription ops"

# 7 — cascade + FTS consistency after the cascade
run "DELETE FROM feed WHERE id = 1;" || fail "feed delete failed"
[ "$(run "SELECT count(*) FROM article;")" = "0" ] || fail "articles did not cascade"
[ "$(run "SELECT count(*) FROM enclosure;")" = "0" ] || fail "enclosures did not cascade"
[ "$(run "SELECT count(*) FROM sync_dirty WHERE op='unsubscribe';")" = "1" ] \
  || fail "queued unsubscribe was lost"
[ "$(run "SELECT count(*) FROM sync_dirty;")" = "1" ] || fail "article sync_dirty rows did not cascade"
[ "$(run "PRAGMA integrity_check;")" = "ok" ] || fail "integrity_check failed after cascade"
run "INSERT INTO article_fts(article_fts) VALUES('integrity-check');" \
  || fail "FTS5 integrity-check failed after cascade"
ok "cascade + FTS5 consistent, unsubscribe queue preserved"

echo "verify_schema: PASS"
