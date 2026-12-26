#!/usr/bin/env bash
# Installs, checks, or removes the Chrome Native Messaging host for Tide RSS Clipper.
#
# Usage:
#   scripts/install_chrome_host.sh [--app /path/to/Tide.app] [--ext-id <id>]
#   scripts/install_chrome_host.sh --status
#   scripts/install_chrome_host.sh --uninstall
set -euo pipefail

HOST_NAME="app.tide.reader"
DEFAULT_EXT_ID="eojdfdhnlipeejekipgciaedpfciafam"
MODE="install"
APP_PATH=""
EXT_ID="$DEFAULT_EXT_ID"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --app)
      if [[ $# -lt 2 || -z "${2:-}" ]]; then
        echo "install_chrome_host: --app requires a path to Tide.app" >&2
        exit 2
      fi
      APP_PATH="$2"
      shift 2
      ;;
    --ext-id)
      if [[ $# -lt 2 || -z "${2:-}" ]]; then
        echo "install_chrome_host: --ext-id requires a 32-character extension ID" >&2
        exit 2
      fi
      EXT_ID="$2"
      shift 2
      ;;
    --uninstall)
      MODE="uninstall"
      shift
      ;;
    --status)
      MODE="status"
      shift
      ;;
    -h|--help)
      echo "usage: $0 [--app /path/to/Tide.app] [--ext-id <id>] [--status|--uninstall]"
      exit 0
      ;;
    *)
      echo "install_chrome_host: unknown option '$1'" >&2
      exit 2
      ;;
  esac
done

OS_NAME="$(uname -s)"
if [[ "$OS_NAME" == "Darwin" ]]; then
  WRAPPER_DIR="$HOME/Library/Application Support/Tide"
  CHROME_DIR="$HOME/Library/Application Support/Google/Chrome/NativeMessagingHosts"
  BROWSER_DIRS=(
    "$CHROME_DIR"
    "$HOME/Library/Application Support/Chromium/NativeMessagingHosts"
    "$HOME/Library/Application Support/BraveSoftware/Brave-Browser/NativeMessagingHosts"
    "$HOME/Library/Application Support/Arc/User Data/NativeMessagingHosts"
    "$HOME/Library/Application Support/Microsoft Edge/NativeMessagingHosts"
  )
else
  XDG_DATA="${XDG_DATA_HOME:-$HOME/.local/share}"
  XDG_CONFIG="${XDG_CONFIG_HOME:-$HOME/.config}"
  WRAPPER_DIR="$XDG_DATA/Tide"
  CHROME_DIR="$XDG_CONFIG/google-chrome/NativeMessagingHosts"
  BROWSER_DIRS=(
    "$CHROME_DIR"
    "$XDG_CONFIG/chromium/NativeMessagingHosts"
    "$XDG_CONFIG/BraveSoftware/Brave-Browser/NativeMessagingHosts"
    "$XDG_CONFIG/microsoft-edge/NativeMessagingHosts"
  )
fi
WRAPPER_PATH="$WRAPPER_DIR/tide-native-host"

if [[ "$MODE" == "status" ]]; then
  status_ok=1
  target_status="missing"
  if [[ -x "$WRAPPER_PATH" ]]; then
    target_exe="$(python3 - "$WRAPPER_PATH" <<'PY'
import shlex, sys
with open(sys.argv[1], "r", encoding="utf-8") as f:
    for line in f:
        line = line.strip()
        if line.startswith("exec "):
            parts = shlex.split(line[5:])
            if parts:
                print(parts[0])
            break
PY
)"
    if [[ -n "$target_exe" && -x "$target_exe" ]]; then
      target_status="present -> $target_exe"
    else
      target_status="broken target: ${target_exe:-<unknown>}"
      status_ok=0
    fi
  else
    status_ok=0
  fi
  echo "Wrapper: $WRAPPER_PATH ($target_status)"
  for dir in "${BROWSER_DIRS[@]}"; do
    manifest="$dir/$HOST_NAME.json"
    if [[ -f "$manifest" ]]; then
      echo "Manifest: $manifest (installed)"
    fi
  done
  if [[ ! -f "$CHROME_DIR/$HOST_NAME.json" ]]; then
    echo "Chrome manifest: $CHROME_DIR/$HOST_NAME.json (missing)"
    status_ok=0
  fi
  [[ $status_ok -eq 1 ]] && exit 0 || exit 1
fi

if [[ "$MODE" == "uninstall" ]]; then
  rm -f "$WRAPPER_PATH"
  for dir in "${BROWSER_DIRS[@]}"; do
    rm -f "$dir/$HOST_NAME.json"
  done
  echo "install_chrome_host: uninstalled $HOST_NAME"
  exit 0
fi

# Validate extension ID (Chrome IDs are 32 chars in a..p).
if [[ ! "$EXT_ID" =~ ^[a-p]{32}$ ]]; then
  echo "install_chrome_host: invalid extension ID '$EXT_ID' (expected 32 lowercase letters a-p)" >&2
  exit 2
fi

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
EXE_PATH=""

if [[ -n "$APP_PATH" ]]; then
  if [[ -x "$APP_PATH/Contents/MacOS/Tide" ]]; then
    EXE_PATH="$(cd "$APP_PATH/Contents/MacOS" && pwd)/Tide"
  elif [[ -f "$APP_PATH" && -x "$APP_PATH" ]]; then
    EXE_PATH="$(cd "$(dirname "$APP_PATH")" && pwd)/$(basename "$APP_PATH")"
  else
    echo "install_chrome_host: could not find executable at '$APP_PATH'" >&2
    exit 1
  fi
else
  if [[ "$OS_NAME" == "Darwin" ]]; then
    for candidate in \
      "$HOME/Applications/Tide.app/Contents/MacOS/Tide" \
      "/Applications/Tide.app/Contents/MacOS/Tide" \
      "$REPO_ROOT/dist/Tide.app/Contents/MacOS/Tide"; do
      if [[ -x "$candidate" ]]; then
        EXE_PATH="$candidate"
        break
      fi
    done
  else
    for candidate in \
      "$HOME/.local/bin/tide" \
      "/usr/local/bin/tide" \
      "/usr/bin/tide" \
      "$REPO_ROOT/build/LinuxRelease/tide"; do
      if [[ -x "$candidate" ]]; then
        EXE_PATH="$candidate"
        break
      fi
    done
  fi
fi

if [[ -z "$EXE_PATH" || ! -x "$EXE_PATH" ]]; then
  echo "install_chrome_host: could not find Tide executable (pass --app /path/to/Tide.app or /path/to/tide)" >&2
  exit 1
fi

mkdir -p "$WRAPPER_DIR"
python3 - "$WRAPPER_PATH" "$EXE_PATH" <<'PY'
import shlex, sys
wrapper_path, exe_path = sys.argv[1], sys.argv[2]
with open(wrapper_path, "w", encoding="utf-8") as f:
    f.write("#!/bin/sh\nexec " + shlex.quote(exe_path) + ' --native-host "$@"\n')
PY
chmod +x "$WRAPPER_PATH"

write_manifest() {
  local dir="$1"
  mkdir -p "$dir"
  python3 - "$dir/$HOST_NAME.json" "$HOST_NAME" "$WRAPPER_PATH" "$EXT_ID" <<'PY'
import json, sys
path, name, wrapper, ext_id = sys.argv[1:5]
data = {
    "name": name,
    "description": "Tide RSS Reader Native Messaging Host",
    "path": wrapper,
    "type": "stdio",
    "allowed_origins": [f"chrome-extension://{ext_id}/"],
}
with open(path, "w", encoding="utf-8") as f:
    json.dump(data, f, indent=2)
    f.write("\n")
PY
  echo "install_chrome_host: wrote $dir/$HOST_NAME.json"
}

write_manifest "$CHROME_DIR"
for dir in "${BROWSER_DIRS[@]}"; do
  [[ "$dir" == "$CHROME_DIR" ]] && continue
  parent="$(dirname "$dir")"
  if [[ -d "$parent" ]]; then
    write_manifest "$dir"
  fi
done

echo "install_chrome_host: done (app: $EXE_PATH, extension ID: $EXT_ID)"
echo "Next: open chrome://extensions, enable Developer mode, click Load unpacked -> extensions/tide-chrome"
