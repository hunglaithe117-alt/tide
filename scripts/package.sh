#!/usr/bin/env bash
# Builds the release app and puts it in dist/Tide-<version>.dmg (or -unsigned.dmg).
#
# Usage: scripts/package.sh
#
# TIDE_SIGN_IDENTITY  "Developer ID Application: …" as listed by `security find-identity -v`.
#                     Without it the result is named -unsigned: it runs on this Mac, but
#                     Gatekeeper blocks it on others.
#
# Next step for a signed build: scripts/notarize.sh
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

identity="${TIDE_SIGN_IDENTITY:-}"
entitlements="cmake/Tide.entitlements"
app="dist/Tide.app"

step() { echo "package: $*"; }

[[ -f docs/RELEASE.md ]] || { echo "package: docs/RELEASE.md is missing" >&2; exit 1; }
if [[ -n "$identity" ]]; then
  [[ -f "$entitlements" ]] || { echo "package: $entitlements is missing" >&2; exit 1; }
fi

step "building"
cmake --preset conan-release > /dev/null
cmake --build --preset conan-release --target tide_bundle

if [[ -d build/Release/Tide.app ]]; then
  built="build/Release/Tide.app"
else
  matches=()
  while IFS= read -r -d '' match; do
    matches+=("$match")
  done < <(find build/Release -maxdepth 4 -name Tide.app -type d -print0 | sort -z)
  if [[ ${#matches[@]} -eq 0 ]]; then
    echo "package: no Tide.app under build/Release" >&2
    exit 1
  fi
  built="${matches[0]}"
  if [[ ${#matches[@]} -gt 1 ]]; then
    echo "package: multiple Tide.app bundles found under build/Release; using $built" >&2
  fi
fi

rm -rf "$app"
mkdir -p dist
ditto "$built" "$app"

version="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$app/Contents/Info.plist")"
signed_dmg="dist/Tide-$version.dmg"
unsigned_dmg="dist/Tide-$version-unsigned.dmg"

if [[ -n "$identity" ]]; then
  step "signing as $identity"
  # Inside out: a signature covers the hashes of the code nested in it.
  while IFS= read -r -d '' file; do
    [[ "$(file -b "$file")" == *Mach-O* ]] || continue
    codesign --force --options runtime --timestamp --sign "$identity" "$file"
  done < <(find "$app/Contents/Frameworks" "$app/Contents/PlugIns" -type f -print0)
  while IFS= read -r -d '' framework; do
    codesign --force --options runtime --timestamp --sign "$identity" "$framework"
  done < <(find "$app/Contents/Frameworks" -depth -name '*.framework' -type d -print0)
  codesign --force --options runtime --timestamp --entitlements "$entitlements" \
    --sign "$identity" "$app"
  dmg="$signed_dmg"
  stale_dmg="$unsigned_dmg"
  verify_flag="--require-signed"
else
  step "UNSIGNED MODE: TIDE_SIGN_IDENTITY is not set; keeping ad-hoc signature (Gatekeeper will block on other Macs)"
  dmg="$unsigned_dmg"
  stale_dmg="$signed_dmg"
  verify_flag="--allow-unsigned"
fi

if [[ -f "$stale_dmg" ]]; then
  step "removing stale $stale_dmg"
  rm -f "$stale_dmg"
fi

codesign --verify --deep --strict --verbose=2 "$app"
scripts/verify_bundle.sh "$verify_flag" "$app"
tests/run_smoke.sh "$app/Contents/MacOS/Tide"

step "writing $dmg"
stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
ditto "$app" "$stage/Tide.app"
ln -s /Applications "$stage/Applications"
cp docs/RELEASE.md "$stage/README.txt"
rm -f "$dmg"
hdiutil create -volname "Tide $version" -srcfolder "$stage" -format UDZO -quiet "$dmg"

if [[ -n "$identity" ]]; then
  step "signing $dmg"
  codesign --timestamp --sign "$identity" "$dmg"
  codesign --verify --verbose=2 "$dmg"
fi
hdiutil verify -quiet "$dmg"

if [[ -n "$identity" ]]; then
  step "done (signed, ready for scripts/notarize.sh): $dmg"
else
  step "done (UNSIGNED — ad-hoc signed, not notarized): $dmg"
fi
