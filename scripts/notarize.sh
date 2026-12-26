#!/usr/bin/env bash
# Notarizes and staples dist/Tide.app, rebuilds and signs dist/Tide-<version>.dmg with the
# stapled app, then notarizes, staples, and validates the disk image.
#
# Usage: scripts/notarize.sh [keychain-profile]
#
# Falls back to TIDE_NOTARY_PROFILE when called with no argument.
# Create the profile once, yourself (it asks for an app-specific password):
#   xcrun notarytool store-credentials <keychain-profile>
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

profile="${1:-${TIDE_NOTARY_PROFILE:-}}"
if [[ -z "$profile" ]]; then
  echo "usage: notarize.sh <keychain-profile> (or set TIDE_NOTARY_PROFILE)" >&2
  exit 2
fi

app="dist/Tide.app"
if [[ ! -d "$app" || ! -f "$app/Contents/Info.plist" ]]; then
  echo "notarize: $app is missing; run scripts/package.sh with TIDE_SIGN_IDENTITY first" >&2
  exit 2
fi
[[ -f docs/RELEASE.md ]] || { echo "notarize: docs/RELEASE.md is missing" >&2; exit 2; }

step() { echo "notarize: $*"; }

# Pre-flight: require a valid Developer ID Application signature (never submit ad-hoc/unsigned).
sig_info="$(codesign -dv --verbose=4 "$app" 2>&1)" || {
  echo "notarize: $app is not signed; run scripts/package.sh with TIDE_SIGN_IDENTITY" >&2
  exit 2
}
if grep -q '^Signature=adhoc$' <<< "$sig_info"; then
  echo "notarize: $app has an ad-hoc signature; Developer ID Application signature required" >&2
  exit 2
fi
authority="$(awk -F= '/^Authority=Developer ID Application:/ { print $2; exit }' <<< "$sig_info")"
if [[ -z "$authority" ]]; then
  echo "notarize: $app is not signed with a 'Developer ID Application' certificate" >&2
  exit 2
fi
identity="${TIDE_SIGN_IDENTITY:-$authority}"
codesign --verify --deep --strict --verbose=2 "$app"

version="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$app/Contents/Info.plist")"
dmg="dist/Tide-$version.dmg"

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

submit_and_check() {
  local artifact="$1"
  local result status id
  result="$(xcrun notarytool submit "$artifact" --keychain-profile "$profile" --wait --output-format plist)"
  status="$(plutil -extract status raw - <<< "$result")"
  if [[ "$status" != "Accepted" ]]; then
    id="$(plutil -extract id raw - <<< "$result")"
    xcrun notarytool log "$id" --keychain-profile "$profile" >&2
    echo "notarize: $artifact rejected ($status)" >&2
    exit 1
  fi
}

# 1. Notarize and staple Tide.app BEFORE packing the DMG so the app copied from the DMG is stapled.
app_zip="$work/Tide-$version.zip"
step "archiving $app for notarization"
ditto -c -k --keepParent "$app" "$app_zip"

step "submitting $app"
submit_and_check "$app_zip"

step "stapling and validating $app"
xcrun stapler staple "$app"
xcrun stapler validate "$app"

# 2. Rebuild and sign the DMG containing the stapled Tide.app.
step "packing stapled $app into $dmg"
stage="$work/stage"
mkdir -p "$stage"
ditto "$app" "$stage/Tide.app"
ln -s /Applications "$stage/Applications"
cp docs/RELEASE.md "$stage/README.txt"
rm -f "$dmg" "dist/Tide-$version-unsigned.dmg"
hdiutil create -volname "Tide $version" -srcfolder "$stage" -format UDZO -quiet "$dmg"

step "signing and verifying $dmg"
codesign --timestamp --sign "$identity" "$dmg"
codesign --verify --verbose=2 "$dmg"
hdiutil verify -quiet "$dmg"

# 3. Notarize, staple, and validate the DMG.
step "submitting $dmg"
submit_and_check "$dmg"

step "stapling and validating $dmg"
xcrun stapler staple "$dmg"
xcrun stapler validate "$dmg"

# 4. Final Gatekeeper and bundle hygiene checks.
step "verifying Gatekeeper acceptance and bundle hygiene"
spctl -a -vv "$app"
spctl -a -vv -t open --context context:primary-signature "$dmg"
scripts/verify_bundle.sh --require-signed "$app"
step "OK: $dmg"
