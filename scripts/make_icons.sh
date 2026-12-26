#!/usr/bin/env bash
# Generates resources/icons/Tide.icns and extensions/tide-chrome/icons/icon-*.png.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/tide-icons.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

mkdir -p "$ROOT/resources/icons" "$ROOT/extensions/tide-chrome/icons"
clang++ -fobjc-arc -O2 -framework AppKit -framework Foundation \
  "$ROOT/scripts/make_icons.mm" -o "$TMP/make_icons"
"$TMP/make_icons" "$ROOT"

python3 - "$ROOT/resources/icons/Tide.iconset" "$ROOT/resources/icons/Tide.icns" <<'PY'
import os, struct, sys

base, out_path = sys.argv[1], sys.argv[2]
mapping = [
    (b"icp4", "icon_16x16.png"),
    (b"icp5", "icon_32x32.png"),
    (b"icp6", "icon_32x32@2x.png"),
    (b"ic07", "icon_128x128.png"),
    (b"ic08", "icon_256x256.png"),
    (b"ic09", "icon_512x512.png"),
    (b"ic10", "icon_512x512@2x.png"),
    (b"ic11", "icon_16x16@2x.png"),
    (b"ic12", "icon_32x32@2x.png"),
    (b"ic13", "icon_128x128@2x.png"),
    (b"ic14", "icon_256x256@2x.png"),
]
chunks = bytearray()
for ostype, name in mapping:
    with open(os.path.join(base, name), "rb") as f:
        data = f.read()
    chunks += ostype + struct.pack(">I", len(data) + 8) + data
with open(out_path, "wb") as f:
    f.write(b"icns" + struct.pack(">I", len(chunks) + 8) + chunks)
PY
rm -rf "$ROOT/resources/icons/Tide.iconset"
echo "make_icons: generated resources/icons/Tide.icns and extensions/tide-chrome/icons/"
