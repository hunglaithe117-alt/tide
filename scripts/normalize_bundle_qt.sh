#!/usr/bin/env bash
# Normalizes Qt deployment artifacts produced by macdeployqt against Homebrew Qt.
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

# Homebrew dylibs (e.g. libwebp, libsharpyuv, libbrotlidec) and Qt plugins (e.g. libqpdf,
# libqsvgicon, libqtvirtualkeyboardplugin) carry LC_RPATH entries that resolve to Homebrew
# at build time but NOT inside Tide.app. Rewrite any unresolved @rpath/ reference that points
# to a bundled file in Contents/Frameworks/ to @executable_path/../Frameworks/<rest> so dyld
# never falls back to /opt/homebrew or fails on a clean Mac.
rewritten_rpaths=0
for scan_dir in "$CONTENTS/MacOS" "$FRAMEWORKS" "$CONTENTS/PlugIns"; do
  [[ -d "$scan_dir" ]] || continue
  while IFS= read -r -d '' file; do
    [[ -L "$file" ]] && continue
    file -b "$file" 2>/dev/null | grep -q 'Mach-O' || continue
    loader_dir="$(dirname "$file")"
    exe_dir="$CONTENTS/MacOS"
    rpaths=()
    while IFS= read -r rp; do
      [[ -n "$rp" ]] && rpaths+=("$rp")
    done < <(otool -l "$file" | awk '/cmd LC_RPATH/{getline; getline; sub(/^ *path /, ""); sub(/ \(offset.*/, ""); print}')
    while IFS= read -r dep; do
      [[ -z "$dep" ]] && continue
      rest="${dep#@rpath/}"
      resolved=0
      for rp in "${rpaths[@]+"${rpaths[@]}"}"; do
        # Ignore build-tree rpaths that strip_build_rpaths.sh will delete immediately after;
        # otherwise a dependency found on this machine (e.g. /opt/homebrew/lib) would be
        # skipped and become unresolved once stripped.
        case "$rp" in
          /Users/*|/opt/homebrew/*|*.conan2/*|*/build/*) continue ;;
        esac
        base="${rp//@loader_path/$loader_dir}"
        base="${base//@executable_path/$exe_dir}"
        if [[ -e "$base/$rest" ]]; then
          resolved=1
          break
        fi
      done
      if [[ $resolved -eq 0 && -e "$FRAMEWORKS/$rest" ]]; then
        install_name_tool -change "$dep" "@executable_path/../Frameworks/$rest" "$file"
        rewritten_rpaths=$((rewritten_rpaths + 1))
      fi
    done < <(otool -L "$file" | tail -n +2 | awk '{print $1}' | grep '^@rpath/' || true)
  done < <(find "$scan_dir" -type f -print0 2>/dev/null)
done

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

echo "normalize_bundle_qt: rewrote $fixed framework id(s), $rewritten_rpaths @rpath dep(s), removed $removed plugin(s)"
