# Tide RSS Clipper (Chrome Extension)

Manifest V3 Chrome extension that automatically detects RSS, Atom, JSON Feed, YouTube, Reddit, and GitHub feeds on any webpage and adds them straight to Tide — **even when the desktop app is closed** (supports both **macOS** and **Linux**).

- **Pinned Extension ID:** `eojdfdhnlipeejekipgciaedpfciafam`
- **Native Messaging Host:** `app.tide.reader`

## Installation

1. Install the Native Messaging helper (one-time setup):
   ```sh
   scripts/install_chrome_host.sh
   ```
   *(Or from inside Tide: **Tools → Chrome Extension... → Set up for Chrome**.)*

2. Open Chrome and navigate to `chrome://extensions/`.
3. Enable **Developer mode** (top-right corner).
4. Click **Load unpacked** (or drag and drop the folder) and choose:
   - `extensions/tide-chrome` in this repository, or
   - macOS: `Tide.app/Contents/Resources/chrome-extension`
   - Linux: `~/.local/share/tide/chrome-extension` (or `/usr/share/tide/chrome-extension`)
5. Pin the **Tide** icon to the Chrome toolbar.

## How It Works

- As you browse, `content.js` automatically detects:
  - Standard `<link rel="alternate">` RSS / Atom / JSON Feed tags
  - Direct XML/Atom/JSON Feed pages opened in Chrome
  - YouTube channels & playlists, Reddit subreddits & post pages, and GitHub repo releases & commits
  - Common feed paths on the same domain
- The number of detected feeds is displayed on the Tide toolbar badge.
- **When Tide is running:** the extension sends an RPC request over the local IPC socket (`QLocalServer`) so the sidebar updates immediately and the app starts fetching right away.
- **When Tide is closed:** the extension invokes `Tide --native-host` (headless, no window opened, releases the DB lock immediately after responding) and writes directly to `tide.db` so new posts are fetched on next launch.
- **Without the helper installed:** the popup falls back to `tide://subscribe?url=...` deep links.

## Uninstall Helper

```sh
scripts/install_chrome_host.sh --uninstall
```
