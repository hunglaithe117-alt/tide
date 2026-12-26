# Tide

[![CI](https://github.com/hunglaithe117-alt/rss-reader/actions/workflows/ci.yml/badge.svg)](https://github.com/hunglaithe117-alt/rss-reader/actions/workflows/ci.yml)

A **100% free, zero-limit, local-first** RSS / Atom / JSON Feed reader for **macOS** and **Linux**, written in C++17 with Qt 6.

Tide has **no accounts, no tiers, no paywalls, and no artificial limits**: unlimited feeds, 1-minute minimum polling, configurable or unlimited retention, FTS5 full-text search across every stored article and note, nested folders, tags, rules & filters, duplicate grouping, full-text article extraction, daily briefing & local dashboard, text-to-speech, native source adapters (YouTube, Mastodon, Bluesky, Telegram, Google News, HTML scrape, IMAP newsletters), webhook integrations, static RSS/HTML publishing, opt-in BYO-key AI, optional self-hosted sync, and the **Tide RSS Clipper** Chrome extension.

## Documentation

| File | Contents |
|---|---|
| [docs/RELEASE.md](docs/RELEASE.md) | 0.1.0 release notes, privacy statement, signing/notarization, benchmarks |
| [docs/LINUX.md](docs/LINUX.md) | Linux dependencies, build, install, packaging (`.tar.gz`/`.deb`), platform differences |
| [extensions/tide-chrome/README.md](extensions/tide-chrome/README.md) | Tide RSS Clipper Chrome extension setup and Native Messaging host |
| [docs/feature-scope.md](docs/feature-scope.md) | Capability specification and engineering milestones (`M1`–`M5`) |
| [docs/architecture.md](docs/architecture.md) | System architecture: strict dependency DAG, threading, budgets, ADRs |
| [docs/schema.sql](docs/schema.sql) | SQLite v1 baseline schema (`001_init.sql` source of truth) |
| [docs/design/README.md](docs/design/README.md) | Detailed Design index and Requirement Traceability Matrix |

## Chrome Extension (Tide RSS Clipper)

Tide ships a Manifest V3 Chrome extension in [`extensions/tide-chrome`](extensions/tide-chrome) (also bundled inside the app) that auto-detects RSS, Atom, JSON Feed, YouTube channels/playlists, Reddit subreddits/posts, and GitHub releases/commits on any webpage and adds them straight to Tide — **even when the desktop app is closed**.

- **From Tide:** open **Tools → Chrome Extension...** (or **Settings → Browser extension**) and click **Set up for Chrome**.
- **From CLI:** run `./scripts/install_chrome_host.sh` (supports both macOS and Linux), then load `extensions/tide-chrome` unpacked in `chrome://extensions/`.

See [extensions/tide-chrome/README.md](extensions/tide-chrome/README.md) for details.

## Migration from Feeder

Export your subscriptions from Feeder (`Settings → Import/Export → Export OPML`) and import the OPML file into Tide (`File → Import OPML` or `Cmd+I`). Nested folders are preserved automatically; no Feeder account or API is used.

## Build on macOS (Conan 2 + CMake)

Requirements: macOS 15.0+, Xcode Command Line Tools, CMake 3.25+, Ninja, Conan 2, and Homebrew Qt 6.

```sh
brew install qt cmake ninja conan
conan profile detect   # once per machine
```

Release build and tests (use `Debug` and `conan-debug` for a debug build):

```sh
conan install . -pr:h conan/macos.profile -of build -s build_type=Release --build=missing
cmake --preset conan-release
cmake --build --preset conan-release
ctest --preset conan-release
```

The `conan-asan`, `conan-tsan`, and `fuzz` presets need their own `conan install`; the command is in each preset's `description` in [CMakePresets.json](CMakePresets.json).

To package a self-contained `Tide.app` and DMG:

```sh
./scripts/package.sh
./scripts/verify_bundle.sh --allow-unsigned dist/Tide.app   # --require-signed for Developer ID builds
```

For local use on macOS, copy `dist/Tide.app` into `~/Applications/` or `/Applications/`.

## Build & Install on Linux

See [docs/LINUX.md](docs/LINUX.md) for Ubuntu/Debian, Fedora, and Arch dependencies and packaging. Quick start:

```sh
conan profile detect   # once per machine
conan install . -pr:h conan/linux.profile -of build/LinuxRelease -s build_type=Release --build=missing
./scripts/package_linux.sh
./scripts/install_linux.sh
```

## Releases (CI/CD)

Prebuilt installers (macOS `.dmg`, Linux `.tar.gz` & `.deb`, Chrome extension `.zip`, and `SHA256SUMS.txt`) are built and published automatically by GitHub Actions ([`.github/workflows/release.yml`](.github/workflows/release.yml)) when a `v*` tag is pushed or the **Release** workflow is triggered manually:

```sh
git tag v0.1.0
git push origin v0.1.0
```

For signed and notarized macOS releases, configure the repository secrets `APPLE_CERT_P12_BASE64`, `APPLE_CERT_PASSWORD`, `APPLE_SIGN_IDENTITY`, `APPLE_NOTARY_APPLE_ID`, `APPLE_NOTARY_TEAM_ID`, and `APPLE_NOTARY_PASSWORD`; without them, CI publishes an ad-hoc signed `-unsigned.dmg`.

## License

Tide is released under the [MIT License](LICENSE). Qt 6 is linked dynamically under LGPLv3. Other dependencies: `libxml2` (MIT), `SQLite` (public domain), `lexbor` (Apache-2.0), `spdlog` (MIT), `fmt` (MIT), `Catch2` (BSL-1.0, test builds only). Full license texts ship inside the app bundle.
