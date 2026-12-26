#!/usr/bin/env bash
# Runs one fuzz target for a number of minutes.
#
# Usage: scripts/fuzz.sh <feed_parser|html_sanitizer|opml_import|search_query> <minutes>
#
# Exits non-zero on a crash, a sanitizer report, or one input slower than the limit. The input is
# saved in tests/fuzz/crashers/. New interesting inputs go to build/Fuzz, not to the source tree.
set -euo pipefail

target="${1:?usage: fuzz.sh <target> <minutes>}"
minutes="${2:?usage: fuzz.sh <target> <minutes>}"
[[ "$minutes" =~ ^[1-9][0-9]*$ ]] || { echo "fuzz: minutes must be a positive integer, got '$minutes'" >&2; exit 2; }

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
binary="$root/build/Fuzz/tests/fuzz/fuzz_$target"
[[ -x "$binary" ]] || { echo "fuzz: $binary is missing; run: cmake --preset fuzz && cmake --build --preset fuzz" >&2; exit 2; }

work="$root/build/Fuzz/corpus/$target"
crashers="$root/tests/fuzz/crashers"
logs="$root/build/Fuzz/logs"
log="$logs/${target}.log"
mkdir -p "$work" "$crashers" "$logs"

# The test suite's sample files seed the fuzzer too. libFuzzer writes only to the first directory.
seeds=("$root/tests/fuzz/corpus/$target")
case "$target" in
  feed_parser)    seeds+=("$root/tests/corpus/feeds") ;;
  html_sanitizer) seeds+=("$root/tests/corpus/html") ;;
  opml_import)    seeds+=("$root/tests/corpus/opml") ;;
esac

# libFuzzer counts -timeout in whole seconds and includes sanitizer overhead (about 3-5x).
status=0
"$binary" "$work" "${seeds[@]}" \
  -max_total_time=$((minutes * 60)) -max_len=1048576 -timeout=5 -rss_limit_mb=2048 \
  -artifact_prefix="$crashers/${target}-" -print_final_stats=1 -verbosity=1 \
  >"$log" 2>&1 || status=$?

if [[ $status -ne 0 ]]; then
  echo "fuzz: $target FAILED (exit $status); full log: $log" >&2
  tail -n 100 "$log" >&2
  exit "$status"
fi

# Print the final DONE summary and stat:: lines without letting the recommended dictionary
# push the DONE cov/ft/corp line off-screen.
summary="$(awk '
  /^#[0-9]+[[:space:]]+DONE/ { capture = 1; in_dict = 0; buf = "" }
  capture {
    if (/^###### Recommended dictionary\./) { in_dict = 1; next }
    if (in_dict) {
      if (/^###### End of recommended dictionary\./) { in_dict = 0; next }
      if (/^(Done [0-9]+ runs|stat::)/) { in_dict = 0 } else { next }
    }
    buf = buf $0 "\n"
  }
  END { printf "%s", buf }
' "$log")"

if [[ -n "$summary" ]]; then
  printf '%s\n' "$summary"
else
  tail -n 40 "$log"
fi
echo "fuzz: $target clean for $minutes min (full log: $log)"
