#!/usr/bin/env bash
# Builds the Linux release binary and packages it into dist/.
#
# Always produces:
#   dist/Tide-<version>-linux-<arch>.tar.gz
#
# Also produces when tools are available:
#   dist/tide_<version>_<deb_arch>.deb   (requires dpkg-deb)
#
# AppImage instructions are printed if appimagetool or linuxdeploy is available.
#
# Usage: scripts/package_linux.sh
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

step() { echo "package_linux: $*"; }

if [[ "$(uname -s)" != "Linux" ]]; then
  echo "package_linux: this script must be run on Linux (detected: $(uname -s))" >&2
  exit 1
fi

if [[ ! -f build/LinuxRelease/Release/generators/conan_toolchain.cmake ]]; then
  echo "package_linux: missing Conan toolchain at build/LinuxRelease/Release/generators/conan_toolchain.cmake" >&2
  echo "Run first:" >&2
  echo "  conan install . -pr:h conan/linux.profile -of build/LinuxRelease -s build_type=Release --build=missing" >&2
  exit 1
fi

version="$(python3 - <<'PY'
import re, sys
with open("CMakeLists.txt", "r", encoding="utf-8") as f:
    text = f.read()
m = re.search(r"project\s*\(\s*tide\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)", text)
if not m:
    sys.exit("package_linux: could not parse VERSION from CMakeLists.txt")
print(m.group(1))
PY
)"

arch="$(uname -m)"
if command -v dpkg > /dev/null 2>&1; then
  deb_arch="$(dpkg --print-architecture)"
else
  case "$arch" in
    x86_64)  deb_arch="amd64" ;;
    aarch64) deb_arch="arm64" ;;
    armv7l)  deb_arch="armhf" ;;
    *)       deb_arch="$arch" ;;
  esac
fi

step "building tide $version ($arch)"
cmake --preset linux-release
cmake --build --preset linux-release --target tide_app

stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT

step "staging install into /usr"
DESTDIR="$stage" cmake --install build/LinuxRelease --prefix /usr

mkdir -p dist

# 1. Tarball (always built).
tar_name="Tide-${version}-linux-${arch}"
tar_root="$stage/$tar_name"
tar_out="dist/${tar_name}.tar.gz"
mkdir -p "$tar_root"
cp -a "$stage/usr/bin" "$tar_root/bin"
cp -a "$stage/usr/share" "$tar_root/share"
cp scripts/install_linux.sh "$tar_root/install_linux.sh"
cp scripts/install_chrome_host.sh "$tar_root/install_chrome_host.sh"
chmod +x "$tar_root/install_linux.sh" "$tar_root/install_chrome_host.sh"
[[ -f LICENSE ]] && cp LICENSE "$tar_root/LICENSE"
[[ -f docs/LINUX.md ]] && cp docs/LINUX.md "$tar_root/README.md"

step "writing $tar_out"
rm -f "$tar_out"
tar -C "$stage" -czf "$tar_out" "$tar_name"

# 2. Debian package (when dpkg-deb is available).
if command -v dpkg-deb > /dev/null 2>&1; then
  deb_root="$stage/deb"
  deb_out="dist/tide_${version}_${deb_arch}.deb"
  mkdir -p "$deb_root/DEBIAN"
  chmod 0755 "$deb_root/DEBIAN"
  cp -a "$stage/usr" "$deb_root/usr"

  # Use an explicit /usr/bin/tide path inside the .deb desktop entry.
  if [[ -f "$deb_root/usr/share/applications/app.tide.reader.desktop" ]]; then
    sed -i 's|^Exec=.*|Exec=/usr/bin/tide %U|' "$deb_root/usr/share/applications/app.tide.reader.desktop"
  fi

  cat > "$deb_root/DEBIAN/control" <<EOF
Package: tide
Version: ${version}
Section: net
Priority: optional
Architecture: ${deb_arch}
Maintainer: Tide Maintainers <noreply@tide.app>
Depends: libc6, libstdc++6, libqt6core6t64 | libqt6core6, libqt6gui6t64 | libqt6gui6, libqt6widgets6t64 | libqt6widgets6, libqt6network6t64 | libqt6network6
Recommends: libsecret-tools, libnotify-bin, speech-dispatcher | espeak-ng, xdg-utils
Description: Local-first RSS, Atom, and JSON Feed reader
 Tide is a free, local-first RSS, Atom, and JSON Feed reader built with
 C++17 and Qt 6, backed by SQLite with FTS5 full-text search.
EOF

  step "writing $deb_out"
  rm -f "$deb_out"
  dpkg-deb --build --root-owner-group "$deb_root" "$deb_out" > /dev/null
else
  step "dpkg-deb not found; skipping .deb package"
fi

# 3. AppImage note (when appimagetool or linuxdeploy is available).
if command -v linuxdeploy > /dev/null 2>&1 || command -v appimagetool > /dev/null 2>&1; then
  step "AppImage tool detected. To build an AppImage from the staged tree:"
  if command -v linuxdeploy > /dev/null 2>&1; then
    echo "  DESTDIR=/tmp/Tide.AppDir cmake --install build/LinuxRelease --prefix /usr"
    echo "  QMAKE=qmake6 linuxdeploy --appdir /tmp/Tide.AppDir \\"
    echo "    --desktop-file /tmp/Tide.AppDir/usr/share/applications/app.tide.reader.desktop \\"
    echo "    --icon-file /tmp/Tide.AppDir/usr/share/icons/hicolor/128x128/apps/app.tide.reader.png \\"
    echo "    --plugin qt --output appimage"
  else
    echo "  # Prepare /tmp/Tide.AppDir with Qt libraries and plugins (e.g. via linuxdeploy --plugin qt),"
    echo "  # then run:"
    echo "  appimagetool /tmp/Tide.AppDir dist/Tide-${version}-${arch}.AppImage"
  fi
fi

step "done"
ls -lh dist/Tide-"${version}"-linux-"${arch}".tar.gz ${deb_out:+"$deb_out"} 2>/dev/null || true
