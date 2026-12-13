#!/usr/bin/env bash
# Bundle hygiene gate (01 §4.2, 08 §1). Fails closed: the deny-list has no allowlist, so a
# dependency on this machine, on Homebrew, or on the Conan cache fails the gate.
#
# Usage: verify_bundle.sh <path-to-app>
set -euo pipefail

APP="${1:?usage: verify_bundle.sh <path-to-app>}"
CONTENTS="$APP/Contents"
[[ -d "$CONTENTS" ]] || { echo "verify_bundle: '$APP' is not an app bundle" >&2; exit 2; }

DENY='/Users/|/opt/homebrew/|\.conan2/|/build/'
problems=0

is_macho() { file -b "$1" 2>/dev/null | grep -q 'Mach-O'; }

fail() { echo "verify_bundle: $*" >&2; problems=$((problems + 1)); }

# 1 — Mach-O payloads must not reference build-tree, home, or package-manager paths.
for scan_dir in "MacOS" "Frameworks" "PlugIns"; do
  [[ -d "$CONTENTS/$scan_dir" ]] || continue
  while IFS= read -r -d '' file; do
    is_macho "$file" || continue
    # Drop the first line (the object's own path) — only its dependencies matter.
    if leaks="$(otool -L "$file" | tail -n +2 | grep -E "$DENY")"; then
      while IFS= read -r line; do
        fail "$(basename "$file") depends on: ${line#"${line%%[![:space:]]*}"}"
      done <<< "$leaks"
    fi
    if leaks="$(otool -l "$file" | awk '/cmd LC_RPATH/{getline; getline; print}' | grep -E "$DENY")"; then
      while IFS= read -r line; do
        fail "$(basename "$file") has build rpath: ${line#"${line%%[![:space:]]*}"}"
      done <<< "$leaks"
    fi
  done < <(find "$CONTENTS/$scan_dir" -type f -print0)
done

# 2 — the two plugins that make the bundle usable at all.
[[ -f "$CONTENTS/PlugIns/platforms/libqcocoa.dylib" ]] \
  || fail "missing Contents/PlugIns/platforms/libqcocoa.dylib (no Cocoa platform plugin)"

# libqcertonlybackend.dylib only validates certificates; it cannot open a TLS connection.
# Require one of the two backends that actually implement HTTPS.
tls_dir="$CONTENTS/PlugIns/tls"
tls_found=""
if [[ -d "$tls_dir" ]]; then
  for candidate in "$tls_dir"/*.dylib; do
    [[ -e "$candidate" ]] || continue
    tls_found="${tls_found:+$tls_found, }$(basename "$candidate")"
  done
fi
if [[ ! -f "$tls_dir/libqsecuretransportbackend.dylib" \
      && ! -f "$tls_dir/libqopensslbackend.dylib" ]]; then
  fail "no working TLS backend under Contents/PlugIns/tls (need libqsecuretransportbackend.dylib or libqopensslbackend.dylib); found: ${tls_found:-nothing}"
fi

# 3 — signature, when one exists.
if codesign -dv "$APP" > /dev/null 2>&1; then
  if ! codesign --verify --deep --strict "$APP" > /dev/null 2>&1; then
    fail "codesign --verify --deep --strict failed"
  fi
else
  echo "verify_bundle: note — bundle is unsigned, skipping codesign verification (expected before M5)"
fi

if [[ $problems -ne 0 ]]; then
  echo "verify_bundle: FAIL ($problems problem(s))" >&2
  exit 1
fi

echo "verify_bundle: OK"
