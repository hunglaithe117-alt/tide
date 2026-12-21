#!/usr/bin/env bash
# Normalizes Qt deployment artifacts produced by macdeployqt against Homebrew Qt (D-018).
#
# macdeployqt rewrites the install names of some bundled frameworks but leaves others
# pointing at the Homebrew prefix. Homebrew also splits Qt modules across formulae, so
# plugins whose modules were not deployed keep unresolved @rpath dependencies. This pass
# rewrites every bundled framework id to the bundle-relative path and removes plugins that
# can never load. Must run before the final codesign; install_name_tool invalidates it.
#
# Usage: normalize_bundle_qt.sh <path-to-app>
set -euo pipefail

APP="${1:?usage: normalize_bundle_qt.sh <path-to-app>}"
CONTENTS="$APP/Contents"
FRAMEWORKS="$CONTENTS/Frameworks"
[[ -d "$CONTENTS" ]] || { echo "normalize_bundle_qt: '$APP' is not an app bundle" >&2; exit 2; }

fixed=0
while IFS= read -r -d '' file; do
  file -b "$file" 2>/dev/null | grep -q 'Mach-O' || continue
  current="$(otool -D "$file" 2>/dev/null | tail -n +2)"
  [[ -n "$current" ]] || continue
  rel="${file#"$FRAMEWORKS/"}"
  target="@executable_path/../Frameworks/$rel"
  if [[ "$current" != "$target" ]]; then
    install_name_tool -id "$target" "$file" 2>/dev/null
    fixed=$((fixed + 1))
  fi
done < <(find "$FRAMEWORKS" -type f -print0 2>/dev/null)

removed=0
while IFS= read -r -d '' plugin; do
  file -b "$plugin" 2>/dev/null | grep -q 'Mach-O' || continue
  unresolved=0
  while IFS= read -r dep; do
    [[ -z "$dep" ]] && continue
    rest="${dep#@rpath/}"
    [[ -e "$FRAMEWORKS/$rest" ]] || unresolved=1
  done < <(otool -L "$plugin" | tail -n +2 | awk '{print $1}' | grep '^@rpath/' || true)
  if [[ $unresolved -eq 1 ]]; then
    rel="${plugin#"$CONTENTS/PlugIns/"}"
    rm -f "$plugin"
    echo "normalize_bundle_qt: removed plugin with unresolved Qt deps: $rel"
    removed=$((removed + 1))
  fi
done < <(find "$CONTENTS/PlugIns" -type f -name '*.dylib' -print0 2>/dev/null)

echo "normalize_bundle_qt: rewrote $fixed framework id(s), removed $removed plugin(s)"
