#!/usr/bin/env bash
# Removes build-tree rpaths from a deployed Tide.app (01 §4.2 step 3).
#
# The linker records the rpaths Conan and the Qt prefix live at; macdeployqt needs them to find
# the frameworks it copies, so they cannot be skipped at link time. Once deployment is done
# they are dead weight that would make the shipped bundle depend on this machine.
#
# Usage: strip_build_rpaths.sh <path-to-app>
set -euo pipefail

APP="${1:?usage: strip_build_rpaths.sh <path-to-app>}"
[[ -d "$APP/Contents" ]] || { echo "strip_build_rpaths: '$APP' is not an app bundle" >&2; exit 2; }

is_macho() { file -b "$1" 2>/dev/null | grep -q 'Mach-O'; }

removed=0
while IFS= read -r -d '' file; do
  is_macho "$file" || continue
  while IFS= read -r rpath; do
    [[ -z "$rpath" ]] && continue
    case "$rpath" in
      /Users/*|/opt/homebrew/*|*.conan2/*|*/build/*)
        install_name_tool -delete_rpath "$rpath" "$file" 2>/dev/null || true
        removed=$((removed + 1))
        ;;
    esac
  done < <(otool -l "$file" | awk '/cmd LC_RPATH/{getline; getline; sub(/^ *path /, ""); sub(/ \(offset.*/, ""); print}')
done < <(find "$APP/Contents" -type f -print0)

echo "strip_build_rpaths: removed $removed build-tree rpath entr$( [[ $removed -eq 1 ]] && echo y || echo ies )"
