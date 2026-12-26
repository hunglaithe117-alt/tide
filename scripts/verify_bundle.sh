#!/usr/bin/env bash
# Bundle hygiene gate. Fails closed: the deny-list has no allowlist, so a
# dependency on this machine, on Homebrew, or on the Conan cache fails the gate.
#
# Usage: verify_bundle.sh [--require-signed|--allow-unsigned] <path-to-app>
#
# By default (--require-signed), the bundle must carry a valid Developer ID Application
# signature (ad-hoc and unsigned bundles fail). Pass --allow-unsigned for local dev/unsigned
# packaging checks.
set -euo pipefail

require_signed=1
APP=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --require-signed)
      require_signed=1
      shift
      ;;
    --allow-unsigned)
      require_signed=0
      shift
      ;;
    -h|--help)
      echo "usage: verify_bundle.sh [--require-signed|--allow-unsigned] <path-to-app>"
      exit 0
      ;;
    -*)
      echo "verify_bundle: unknown option '$1'" >&2
      exit 2
      ;;
    *)
      if [[ -n "$APP" ]]; then
        echo "verify_bundle: unexpected extra argument '$1'" >&2
        exit 2
      fi
      APP="$1"
      shift
      ;;
  esac
done

[[ -n "$APP" ]] || { echo "usage: verify_bundle.sh [--require-signed|--allow-unsigned] <path-to-app>" >&2; exit 2; }
CONTENTS="$APP/Contents"
[[ -d "$CONTENTS" ]] || { echo "verify_bundle: '$APP' is not an app bundle" >&2; exit 2; }

DENY='/Users/|/opt/homebrew/|\.conan2/|/build/'
problems=0

is_macho() { file -b "$1" 2>/dev/null | grep -q 'Mach-O'; }

fail() { echo "verify_bundle: $*" >&2; problems=$((problems + 1)); }

# 1 — Mach-O payloads must not reference build-tree, home, or package-manager paths,
#     and every @rpath/ dependency must resolve inside Contents/ via that binary's LC_RPATHs.
for scan_dir in "MacOS" "Frameworks" "PlugIns"; do
  [[ -d "$CONTENTS/$scan_dir" ]] || continue
  while IFS= read -r -d '' file; do
    [[ -L "$file" ]] && continue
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
        base="${rp//@loader_path/$loader_dir}"
        base="${base//@executable_path/$exe_dir}"
        if [[ -e "$base/$rest" ]]; then
          resolved=1
          break
        fi
      done
      if [[ $resolved -eq 0 ]]; then
        fail "$(basename "$file") has unresolved @rpath dependency: $dep"
      fi
    done < <(otool -L "$file" | tail -n +2 | awk '{print $1}' | grep '^@rpath/' || true)
  done < <(find "$CONTENTS/$scan_dir" -type f -print0)
done

# 2 — Required Qt plugins.
[[ -f "$CONTENTS/PlugIns/platforms/libqcocoa.dylib" ]] \
  || fail "missing Contents/PlugIns/platforms/libqcocoa.dylib (no Cocoa platform plugin)"

styles_dir="$CONTENTS/PlugIns/styles"
styles_count=0
if [[ -d "$styles_dir" ]]; then
  for candidate in "$styles_dir"/*.dylib; do
    [[ -e "$candidate" ]] || continue
    styles_count=$((styles_count + 1))
  done
fi
[[ $styles_count -gt 0 ]] \
  || fail "missing Qt style plugin under Contents/PlugIns/styles (expected e.g. libqmacstyle.dylib)"

img_dir="$CONTENTS/PlugIns/imageformats"
img_count=0
if [[ -d "$img_dir" ]]; then
  for candidate in "$img_dir"/*.dylib; do
    [[ -e "$candidate" ]] || continue
    img_count=$((img_count + 1))
  done
fi
[[ $img_count -gt 0 ]] \
  || fail "missing Qt imageformat plugins under Contents/PlugIns/imageformats (expected e.g. libqjpeg.dylib)"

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

# 3 — Third-party license texts (LGPLv3 requirement for dynamic Qt).
licenses_dir="$CONTENTS/Resources/licenses"
if [[ ! -d "$licenses_dir" ]]; then
  fail "missing Contents/Resources/licenses directory"
elif [[ ! -s "$licenses_dir/lgpl-3.0.txt" ]]; then
  fail "missing or empty Contents/Resources/licenses/lgpl-3.0.txt"
fi

# 3b — Every bundled library has its licence text.
manifest="$licenses_dir/bundled-libraries.tsv"
if [[ ! -s "$manifest" ]]; then
  fail "missing Contents/Resources/licenses/bundled-libraries.tsv"
else
  for dylib in "$CONTENTS"/Frameworks/*.dylib; do
    [[ -e "$dylib" ]] || continue
    name="${dylib##*/}"
    text="$(awk -F'\t' -v lib="$name" '$1 !~ /^#/ && index(lib, $1) == 1 { print $2; exit }' "$manifest")"
    if [[ -z "$text" ]]; then
      fail "no licence listed for bundled library $name"
    elif [[ ! -s "$licenses_dir/$text" ]]; then
      fail "missing licence text $text for $name"
    fi
  done
fi

# 4 — Signature check: distinguish unsigned, ad-hoc, and Developer ID cleanly.
if sig_info="$(codesign -dv --verbose=4 "$APP" 2>&1)"; then
  sig_valid=1
  if ! verify_err="$(codesign --verify --deep --strict "$APP" 2>&1)"; then
    sig_valid=0
    fail "codesign --verify --deep --strict failed${verify_err:+: $verify_err}"
  fi
  if grep -q '^Signature=adhoc$' <<< "$sig_info"; then
    if [[ $require_signed -eq 1 ]]; then
      fail "bundle is ad-hoc signed (Signature=adhoc); Developer ID Application signature required (pass --allow-unsigned for local dev builds)"
    else
      echo "verify_bundle: note — unsigned/dev mode: bundle is ad-hoc signed (Signature=adhoc, not Developer ID)"
    fi
  elif grep -q '^Authority=Developer ID Application:' <<< "$sig_info"; then
    if [[ $sig_valid -eq 1 ]]; then
      authority="$(awk -F= '/^Authority=Developer ID Application:/ { print $2; exit }' <<< "$sig_info")"
      echo "verify_bundle: signed with $authority"
    fi
  else
    if [[ $require_signed -eq 1 ]]; then
      fail "bundle is not signed with a 'Developer ID Application' certificate"
    else
      echo "verify_bundle: note — unsigned/dev mode: bundle signature is not Developer ID"
    fi
  fi
else
  if [[ $require_signed -eq 1 ]]; then
    fail "bundle is unsigned; Developer ID Application signature required (pass --allow-unsigned for local dev builds)"
  else
    echo "verify_bundle: note — unsigned/dev mode: bundle is unsigned, skipping codesign verification"
  fi
fi

if [[ $problems -ne 0 ]]; then
  echo "verify_bundle: FAIL ($problems problem(s))" >&2
  exit 1
fi

echo "verify_bundle: OK"
