#!/bin/bash
# Compares the HTML corpus golden files with what the code produces now.
#
#   regen_corpus.sh           print the differences
#   regen_corpus.sh --check   the same, and exit 1 when there are any
#   regen_corpus.sh --write   print the differences, then accept them
#
# TIDE_TESTS names the test binary; the default is the Debug build.
set -euo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
tests="${TIDE_TESTS:-$root/build/Debug/tests/tide_tests}"
corpus="$root/tests/corpus/html"
mode="${1:-}"

actual="$(mktemp -d)"
trap 'rm -rf "$actual"' EXIT
mkdir "$actual/reader"

TIDE_CORPUS_OUT="$actual" "$tests" \
    "test_html_sanitizer_corpus_matches_the_golden_twins,test_reader_html_corpus_matches_the_golden_twins" \
    > "$actual/log" || { cat "$actual/log" >&2; exit 1; }
rm "$actual/log"

differs=0
while IFS= read -r file; do
    if ! diff -u "$corpus/$file" "$actual/$file" 2>/dev/null; then
        differs=1
        [[ -e "$corpus/$file" ]] || echo "new: $file"
        [[ "$mode" != "--write" ]] || cp "$actual/$file" "$corpus/$file"
    fi
done < <(cd "$actual" && find . -type f | sort)

# A golden file whose input was deleted.
while IFS= read -r file; do
    if [[ ! -e "$actual/$file" ]]; then
        echo "stale: $file"
        differs=1
    fi
done < <(cd "$corpus" && find . -type f -name '*.expected.*' | sort)

[[ "$mode" != "--check" ]] || exit "$differs"
