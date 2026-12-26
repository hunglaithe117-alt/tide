# Tide on Linux

Tide is a free, local-first RSS / Atom / JSON Feed reader written in C++17 with Qt 6. There are no accounts, subscriptions, paywalls, or artificial limits.

## Required Packages

Install a C++17 compiler, CMake 3.25+, Ninja, Qt 6, Python 3, and the optional desktop integration tools used at runtime (`secret-tool`, `notify-send`, `spd-say` / `espeak-ng`, `xdg-utils`).

### Ubuntu / Debian

```sh
sudo apt update
sudo apt install -y \
  build-essential cmake ninja-build pkg-config python3 zlib1g-dev \
  qt6-base-dev \
  libsecret-tools libnotify-bin speech-dispatcher xdg-utils
```

### Fedora

```sh
sudo dnf install -y \
  gcc-c++ cmake ninja-build pkgconf-pkg-config python3 zlib-devel \
  qt6-qtbase-devel \
  libsecret libnotify speech-dispatcher xdg-utils
```

### Arch Linux

```sh
sudo pacman -S --needed \
  base-devel cmake ninja pkgconf python zlib \
  qt6-base \
  libsecret libnotify speech-dispatcher xdg-utils
```

Install Conan 2 (if not already available from your distro):

```sh
pipx install conan      # or: python3 -m pip install --user conan
conan profile detect    # once per machine
```

Conan builds the remaining C/C++ dependencies (`sqlite3` with FTS5, `libxml2`, `lexbor`, `spdlog`, and `catch2` for tests). Qt 6 is linked dynamically from the system packages above.

## Build and Test

Debug build and test suite:

```sh
conan install . -pr:h conan/linux.profile -of build/LinuxDebug -s build_type=Debug --build=missing
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug
```

Release build and test suite:

```sh
conan install . -pr:h conan/linux.profile -of build/LinuxRelease -s build_type=Release --build=missing
cmake --preset linux-release
cmake --build --preset linux-release
ctest --preset linux-release
```

The built executable is `build/LinuxRelease/tide` (or `build/LinuxDebug/tide`), with `chrome-extension/` and `licenses/` copied beside it so you can run it straight from the build directory.

## Install Locally

To install Tide for the current user under `~/.local` (binary, `.desktop` entry, hicolor icons, Chrome extension, third-party licenses, `tide://` URL handler, and Chrome Native Messaging host):

```sh
./scripts/install_linux.sh
```

Options:

- `--prefix <dir>` — install into a different prefix (default: `~/.local`).
- `--from <dir>` — install from a specific build directory or extracted release tarball.
- `--ext-id <id>` — override the Chrome extension ID passed to `install_chrome_host.sh`.
- `--skip-chrome-host` — skip Chrome Native Messaging setup.
- `--uninstall` — remove installed files and the Native Messaging host (preserves `~/.local/share/Tide/` and `~/.local/state/Tide/`).

If `~/.local/bin` is not in your `PATH`, add it in your shell profile to invoke `tide` from a terminal. The `.desktop` entry uses the absolute installed path so desktop launchers work regardless.

## Packaging

Build a distributable release tarball (and a `.deb` when `dpkg-deb` is installed):

```sh
./scripts/package_linux.sh
```

Outputs are written to `dist/`:

- `dist/Tide-<version>-linux-<arch>.tar.gz` — always generated. Contains `bin/tide`, `share/`, `install_linux.sh`, `install_chrome_host.sh`, `LICENSE`, and this guide.
- `dist/tide_<version>_<deb_arch>.deb` — generated when `dpkg-deb` is available, with runtime `Depends` on Qt 6 and `Recommends` for `libsecret-tools`, `libnotify-bin`, `speech-dispatcher | espeak-ng`, and `xdg-utils`.

To build an AppImage, stage with `DESTDIR=/tmp/Tide.AppDir cmake --install build/LinuxRelease --prefix /usr` and run `linuxdeploy --plugin qt --output appimage` (with `QMAKE=qmake6`).

## Tide RSS Clipper (Chrome Extension)

The **Tide RSS Clipper** extension discovers RSS, Atom, JSON Feed, YouTube, Reddit, and GitHub feeds on the active tab and adds them directly to Tide — even when the desktop app is closed.

- **Fixed extension ID:** `eojdfdhnlipeejekipgciaedpfciafam`
- **Native Messaging host:** `app.tide.reader`

Setup:

1. Install the Native Messaging host (`scripts/install_linux.sh` runs this automatically):
   ```sh
   scripts/install_chrome_host.sh --app "$HOME/.local/bin/tide"
   ```
2. Open `chrome://extensions/` in Chrome (or Chromium / Brave / Edge).
3. Enable **Developer mode**.
4. Click **Load unpacked** and select `~/.local/share/tide/chrome-extension` (or `extensions/tide-chrome` from this repository).
5. Pin the **Tide** icon to the toolbar.

To remove the host configuration:

```sh
scripts/install_chrome_host.sh --uninstall
```

Note: browsers installed via Flatpak or Snap are sandboxed and may not see host-side Native Messaging manifests without additional permissions.

## Platform Differences (macOS vs Linux)

| Capability | macOS | Linux |
|---|---|---|
| Secrets (API keys, IMAP, sync tokens) | Keychain (`Security.framework`, `app.tide.reader`) | Secret Service (`secret-tool` / `libsecret-tools`) |
| Notifications | `UserNotifications.framework` | `notify-send` (`libnotify-bin`) |
| Launch at login | `SMAppService` | XDG autostart (`~/.config/autostart/app.tide.reader.desktop`) |
| Text-to-speech | `AVFoundation` | `spd-say` / `espeak-ng` |
| Dock / taskbar unread badge | `AppKit` Dock badge | No-op |
| Deep links (`tide://`) | Launch Services (`Info.plist`) | Freedesktop `.desktop` + `xdg-mime` |
| Data directory (`tide.db`, `backups/`) | `~/Library/Application Support/Tide/` | `~/.local/share/Tide/` |
| Diagnostic log | `~/Library/Logs/Tide/tide.log` | `~/.local/state/Tide/tide.log` |
| Packaging | `Tide.app` / `.dmg` (`scripts/package.sh`) | `.tar.gz` / `.deb` / optional AppImage (`scripts/package_linux.sh`) |

## License

Tide is released under the **MIT License** (`LICENSE`). Qt 6 is linked **dynamically** under **LGPLv3**. Full third-party license texts ship in `share/tide/licenses/` (and `licenses/` beside the build-tree binary).
