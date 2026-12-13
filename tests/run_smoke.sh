#!/usr/bin/env bash
# Runs the shipped executable's --smoke contract in a throwaway data dir with a wiped Qt
# environment (01 §4.2). The path argument is the built .app executable.
#
# The contract: exit 0, exactly one line on stdout, valid JSON, smoke "ok", schema_version "1",
# db at $TIDE_DATA_DIR/tide.db, and a second sequential run printing the same JSON. stderr may
# carry the log lines; only stdout is asserted on.
set -euo pipefail

APP="$1"
DATA="$(mktemp -d "${TMPDIR:-/tmp}/tide-smoke.XXXXXX")"
OUT="$(mktemp -d "${TMPDIR:-/tmp}/tide-smoke-out.XXXXXX")"
trap 'rm -rf "$DATA" "$OUT"' EXIT

# Runs --smoke once with prefix $1 and records the exit status in RUN_RC.
run_smoke_once() {
  local prefix="$1"
  set +e
  env -u QT_PLUGIN_PATH -u DYLD_LIBRARY_PATH -u DYLD_FRAMEWORK_PATH \
      TIDE_DATA_DIR="$DATA" QT_QPA_PLATFORM=offscreen \
      "$APP" --smoke > "$OUT/$prefix.out" 2> "$OUT/$prefix.err"
  RUN_RC=$?
  set -e
}

# Asserts that the captured stdout is a single JSON line with the 01 §4.2 fields.
validate_stdout() {
  local prefix="$1"

  local line_count
  line_count="$(wc -l < "$OUT/$prefix.out" | tr -d '[:space:]')"
  if [[ "$line_count" != "1" ]]; then
    echo "run_smoke: stdout must be exactly one line, got ${line_count}" >&2
    cat "$OUT/$prefix.err" >&2
    exit 1
  fi

  python3 - "$OUT/$prefix.out" "$DATA/tide.db" <<'PY'
import json
import sys

source, expected_db = sys.argv[1], sys.argv[2]
with open(source, encoding="utf-8") as handle:
    raw = handle.read()
try:
    document = json.loads(raw)
except json.JSONDecodeError as error:
    print(f"run_smoke: stdout is not valid JSON: {error}", file=sys.stderr)
    sys.exit(1)
if document.get("smoke") != "ok":
    print(f"run_smoke: smoke is {document.get('smoke')!r}, want 'ok'", file=sys.stderr)
    sys.exit(1)
if document.get("schema_version") != "1":
    print(
        f"run_smoke: schema_version is {document.get('schema_version')!r}, want '1'",
        file=sys.stderr,
    )
    sys.exit(1)
if document.get("db") != expected_db:
    print(
        f"run_smoke: db is {document.get('db')!r}, want {expected_db!r}",
        file=sys.stderr,
    )
    sys.exit(1)
PY
}

run_smoke_once first
if [[ $RUN_RC -ne 0 ]]; then
  cat "$OUT/first.err" >&2
  echo "run_smoke: --smoke exited $RUN_RC" >&2
  exit 1
fi
validate_stdout first

# A second launch against the same directory must report the same database and JSON.
run_smoke_once second
if [[ $RUN_RC -ne 0 ]]; then
  cat "$OUT/second.err" >&2
  echo "run_smoke: second --smoke exited $RUN_RC" >&2
  exit 1
fi
validate_stdout second

if ! cmp -s "$OUT/first.out" "$OUT/second.out"; then
  echo "run_smoke: second run printed different JSON" >&2
  diff -u "$OUT/first.out" "$OUT/second.out" >&2 || true
  exit 1
fi

cat "$OUT/first.out"
