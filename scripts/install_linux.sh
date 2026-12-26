#!/usr/bin/env bash
# User-level Linux installer for Tide (defaults to ~/.local).
#
# Installs the binary, .desktop entry, hicolor icons, Chrome extension, third-party
# licenses, registers the tide:// URL handler, and configures Chrome Native Messaging.
#
# Works from either:
#   - a source checkout with a built build/LinuxRelease/tide binary
#   - an extracted Tide-<version>-linux-<arch>.tar.gz directory
#   - an explicit --from <dir> pointing at a build dir or extracted tarball
#
# Usage:
#   scripts/install_linux.sh [--prefix ~/.local] [--from <dir>] [--ext-id <id>] [--skip-chrome-host]
#   scripts/install_linux.sh [--prefix ~/.local] --uninstall
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

PREFIX="$HOME/.local"
FROM_DIR=""
EXT_ID=""
SKIP_CHROME_HOST=0
MODE="install"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --prefix)
      if [[ $# -lt 2 || -z "${2:-}" ]]; then
        echo "install_linux: --prefix requires a directory path" >&2
        exit 2
      fi
      PREFIX="$2"
      shift 2
      ;;
    --from)
      if [[ $# -lt 2 || -z "${2:-}" ]]; then
        echo "install_linux: --from requires a directory path" >&2
        exit 2
      fi
      FROM_DIR="$2"
      shift 2
      ;;
    --ext-id)
      if [[ $# -lt 2 || -z "${2:-}" ]]; then
        echo "install_linux: --ext-id requires a 32-character extension ID" >&2
        exit 2
      fi
      EXT_ID="$2"
      shift 2
      ;;
    --skip-chrome-host)
      SKIP_CHROME_HOST=1
      shift
      ;;
    --uninstall)
      MODE="uninstall"
      shift
      ;;
    -h|--help)
      echo "usage: $0 [--prefix ~/.local] [--from <dir>] [--ext-id <id>] [--skip-chrome-host] [--uninstall]"
      exit 0
      ;;
    *)
      echo "install_linux: unknown option '$1'" >&2
      exit 2
      ;;
  esac
done

# Strip trailing slash unless PREFIX is "/".
if [[ "$PREFIX" != "/" ]]; then
  PREFIX="${PREFIX%/}"
fi

find_chrome_host_script() {
  local candidate
  for candidate in \
    "$SCRIPT_DIR/install_chrome_host.sh" \
    "$REPO_ROOT/scripts/install_chrome_host.sh"; do
    if [[ -x "$candidate" ]]; then
      echo "$candidate"
      return 0
    fi
  done
  return 1
}

refresh_desktop_caches() {
  if command -v update-desktop-database > /dev/null 2>&1; then
    update-desktop-database "$PREFIX/share/applications" > /dev/null 2>&1 || true
  fi
  if command -v gtk-update-icon-cache > /dev/null 2>&1; then
    gtk-update-icon-cache -f -t "$PREFIX/share/icons/hicolor" > /dev/null 2>&1 || true
  fi
}

if [[ "$MODE" == "uninstall" ]]; then
  rm -f "$PREFIX/bin/tide"
  rm -f "$PREFIX/share/applications/app.tide.reader.desktop"
  for size in 16 32 48 128; do
    rm -f "$PREFIX/share/icons/hicolor/${size}x${size}/apps/app.tide.reader.png"
  done
  rm -rf "$PREFIX/share/tide/chrome-extension" "$PREFIX/share/tide/licenses"
  rmdir "$PREFIX/share/tide" 2>/dev/null || true
  refresh_desktop_caches

  if [[ "$SKIP_CHROME_HOST" -eq 0 ]]; then
    if host_script="$(find_chrome_host_script)"; then
      "$host_script" --uninstall || true
    fi
  fi

  echo "install_linux: removed Tide from $PREFIX"
  echo "install_linux: user data (~/.local/share/Tide) and logs (~/.local/state/Tide) were preserved"
  exit 0
fi

# Locate source artifacts.
SRC_BIN=""
SRC_DESKTOP=""
SRC_EXT=""
SRC_LICENSES=""
SRC_ICON_MODE="" # "hicolor" or "flat"
SRC_ICONS_ROOT=""

try_layout() {
  local dir="$1"
  [[ -d "$dir" ]] || return 1

  # Layout A: extracted tarball / prefix (<dir>/bin/tide or <dir>/usr/bin/tide).
  local base=""
  if [[ -x "$dir/bin/tide" ]]; then
    base="$dir"
  elif [[ -x "$dir/usr/bin/tide" ]]; then
    base="$dir/usr"
  fi
  if [[ -n "$base" ]]; then
    SRC_BIN="$base/bin/tide"
    [[ -f "$base/share/applications/app.tide.reader.desktop" ]] && SRC_DESKTOP="$base/share/applications/app.tide.reader.desktop"
    [[ -d "$base/share/tide/chrome-extension" ]] && SRC_EXT="$base/share/tide/chrome-extension"
    [[ -d "$base/share/tide/licenses" ]] && SRC_LICENSES="$base/share/tide/licenses"
    if [[ -d "$base/share/icons/hicolor" ]]; then
      SRC_ICON_MODE="hicolor"
      SRC_ICONS_ROOT="$base/share/icons/hicolor"
    fi
    return 0
  fi

  # Layout B: CMake build directory (<dir>/tide).
  if [[ -x "$dir/tide" ]]; then
    SRC_BIN="$dir/tide"
    [[ -f "$dir/app.tide.reader.desktop" ]] && SRC_DESKTOP="$dir/app.tide.reader.desktop"
    [[ -d "$dir/chrome-extension" ]] && SRC_EXT="$dir/chrome-extension"
    [[ -d "$dir/licenses" ]] && SRC_LICENSES="$dir/licenses"
    return 0
  fi

  return 1
}

if [[ -n "$FROM_DIR" ]]; then
  if ! try_layout "$FROM_DIR"; then
    echo "install_linux: could not find a runnable 'tide' binary under '$FROM_DIR'" >&2
    exit 1
  fi
else
  for candidate in \
    "$SCRIPT_DIR" \
    "$REPO_ROOT/build/LinuxRelease" \
    "$REPO_ROOT/build/LinuxDebug"; do
    if try_layout "$candidate"; then
      break
    fi
  done
fi

if [[ -z "$SRC_BIN" ]]; then
  echo "install_linux: could not find a built 'tide' binary." >&2
  echo "Build first with:" >&2
  echo "  conan install . -pr:h conan/linux.profile -of build/LinuxRelease -s build_type=Release --build=missing" >&2
  echo "  cmake --preset linux-release && cmake --build --preset linux-release --target tide_app" >&2
  echo "Or pass --from <build-or-tarball-dir>." >&2
  exit 1
fi

# Fall back to repo assets when installing from a build tree.
[[ -z "$SRC_DESKTOP" && -f "$REPO_ROOT/resources/linux/app.tide.reader.desktop.in" ]] && \
  SRC_DESKTOP="$REPO_ROOT/resources/linux/app.tide.reader.desktop.in"
[[ -z "$SRC_EXT" && -d "$REPO_ROOT/extensions/tide-chrome" ]] && \
  SRC_EXT="$REPO_ROOT/extensions/tide-chrome"
[[ -z "$SRC_LICENSES" && -d "$REPO_ROOT/resources/licenses" ]] && \
  SRC_LICENSES="$REPO_ROOT/resources/licenses"
if [[ -z "$SRC_ICON_MODE" && -d "$REPO_ROOT/extensions/tide-chrome/icons" ]]; then
  SRC_ICON_MODE="flat"
  SRC_ICONS_ROOT="$REPO_ROOT/extensions/tide-chrome/icons"
fi

if [[ -z "$SRC_DESKTOP" || -z "$SRC_EXT" || -z "$SRC_LICENSES" || -z "$SRC_ICON_MODE" ]]; then
  echo "install_linux: missing required assets beside '$SRC_BIN'" >&2
  echo "  desktop:    ${SRC_DESKTOP:-<missing>}" >&2
  echo "  extension:  ${SRC_EXT:-<missing>}" >&2
  echo "  licenses:   ${SRC_LICENSES:-<missing>}" >&2
  echo "  icons:      ${SRC_ICONS_ROOT:-<missing>}" >&2
  exit 1
fi

mkdir -p \
  "$PREFIX/bin" \
  "$PREFIX/share/applications" \
  "$PREFIX/share/tide"

echo "install_linux: installing Tide to $PREFIX"
install -m 0755 "$SRC_BIN" "$PREFIX/bin/tide"

for size in 16 32 48 128; do
  if [[ "$SRC_ICON_MODE" == "hicolor" ]]; then
    icon_src="$SRC_ICONS_ROOT/${size}x${size}/apps/app.tide.reader.png"
  else
    icon_src="$SRC_ICONS_ROOT/icon-${size}.png"
  fi
  icon_dst_dir="$PREFIX/share/icons/hicolor/${size}x${size}/apps"
  mkdir -p "$icon_dst_dir"
  install -m 0644 "$icon_src" "$icon_dst_dir/app.tide.reader.png"
done

# Write .desktop file with the exact installed binary path so GUI launchers do not
# depend on ~/.local/bin being in PATH.
python3 - "$SRC_DESKTOP" "$PREFIX/share/applications/app.tide.reader.desktop" "$PREFIX/bin/tide" <<'PY'
import re, sys
src_path, dst_path, exe_path = sys.argv[1:4]
with open(src_path, "r", encoding="utf-8") as f:
    content = f.read()

if any(c.isspace() for c in exe_path) or any(c in exe_path for c in '"\\$`'):
    escaped = exe_path.replace("\\", "\\\\").replace('"', '\\"').replace("$", "\\$").replace("`", "\\`")
    exec_value = f'"{escaped}"'
else:
    exec_value = exe_path

if "@TIDE_EXEC_PATH@" in content:
    content = content.replace("@TIDE_EXEC_PATH@", exec_value)
else:
    content = re.sub(r"^Exec=.*$", f"Exec={exec_value} %U", content, count=1, flags=re.MULTILINE)

with open(dst_path, "w", encoding="utf-8") as f:
    f.write(content)
PY
chmod 0644 "$PREFIX/share/applications/app.tide.reader.desktop"

rm -rf "$PREFIX/share/tide/chrome-extension" "$PREFIX/share/tide/licenses"
cp -a "$SRC_EXT" "$PREFIX/share/tide/chrome-extension"
cp -a "$SRC_LICENSES" "$PREFIX/share/tide/licenses"

refresh_desktop_caches

if command -v xdg-mime > /dev/null 2>&1; then
  xdg-mime default app.tide.reader.desktop x-scheme-handler/tide > /dev/null 2>&1 || true
fi

if [[ "$SKIP_CHROME_HOST" -eq 0 ]]; then
  if host_script="$(find_chrome_host_script)"; then
    host_args=(--app "$PREFIX/bin/tide")
    if [[ -n "$EXT_ID" ]]; then
      host_args+=(--ext-id "$EXT_ID")
    fi
    "$host_script" "${host_args[@]}"
  else
    echo "install_linux: warning: install_chrome_host.sh not found; skipped Chrome Native Messaging setup" >&2
  fi
fi

echo "install_linux: done"
echo "  binary:    $PREFIX/bin/tide"
echo "  desktop:   $PREFIX/share/applications/app.tide.reader.desktop"
echo "  extension: $PREFIX/share/tide/chrome-extension"
echo "  licenses:  $PREFIX/share/tide/licenses"

case ":$PATH:" in
  *":$PREFIX/bin:"*) ;;
  *)
    echo "Note: $PREFIX/bin is not in your PATH. Add it in your shell profile to run 'tide' directly."
    ;;
esac
