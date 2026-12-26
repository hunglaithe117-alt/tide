# Tide 0.1.0 Release Notes

Tide is a free, local-first RSS / Atom / JSON Feed reader for macOS 15.0 or later, written in C++17 with Qt 6. There are no accounts, subscriptions, paywalls, or artificial limits.

## Highlights

- Unlimited feeds, nested folders, tags, and local retention backed by SQLite (WAL + FTS5 full-text search).
- Safe feed parsing (`libxml2` with external entities disabled) and HTML sanitization (`lexbor` allowlist).
- Rules and filters, duplicate grouping, full-text article extraction, daily briefing, and local dashboard.
- Native source adapters (YouTube, Mastodon, Bluesky, Telegram, Google News, HTML scrape, IMAP newsletters), webhook integrations, static RSS/HTML publishing, opt-in BYO-key AI, and macOS TTS.
- **Tide RSS Clipper Chrome extension** (Manifest V3, see `extensions/tide-chrome/README.md`): auto-detects RSS/Atom/JSON, YouTube, Reddit, and GitHub feeds and adds them directly via Native Messaging even when Tide is closed. Open **Tools → Chrome Extension...** for guided setup.
- **Cross-platform macOS & Linux support:** Linux builds use XDG paths, Secret Service (`secret-tool`), `notify-send`, XDG autostart, and `spd-say`/`espeak-ng`. See `docs/LINUX.md` for dependencies, packaging (`.tar.gz`/`.deb`), and installation.
- macOS integrations: app icon (`Tide.icns`), Keychain secret storage (`app.tide.reader`), Dock badge, notifications, login item, power management, and `tide://` deep links.

## Migrating from Feeder

1. In Feeder, choose **Settings → Import/Export → Export OPML**.
2. In Tide, import the exported `.opml` file via **File → Import OPML**.
3. Nested folders and feed URLs are preserved locally. No Feeder account, token, or API is used.

## Privacy Statement

- Tide runs entirely on your Mac. Feed data, rules, notes, and search indexes are stored locally in `~/Library/Application Support/Tide/tide.db` Snapshots are written to `backups/` beside it once a day while Tide is running (first about five minutes after launch) and when you press **Back up now** in Settings; the three newest are kept.
- No telemetry, analytics, or crash reports are sent anywhere.
- Network requests fetch your feeds, the site icons, pictures and full-text pages their posts point to, and the optional services you configure (for example, webhooks, IMAP newsletters, self-hosted sync, or AI with your own key).
- Secrets (API keys, IMAP passwords, webhook URLs, sync tokens) are stored in the macOS Keychain and redacted from diagnostic logs (`~/Library/Logs/Tide/tide.log`). Unsubscribing from a mailbox removes its password.

## Installation & Gatekeeper Note (Unsigned Builds)

Builds produced without a Developer ID certificate are named `Tide-<version>-unsigned.dmg` and carry only an ad-hoc signature. They are **not** notarized by Apple, so macOS Gatekeeper will warn or block launch when downloaded or copied to another Mac.

To release a signed and notarized build:

```sh
TIDE_SIGN_IDENTITY="Developer ID Application: <Your Name> (<TEAMID>)" ./scripts/package.sh
./scripts/notarize.sh <keychain-profile>   # or set TIDE_NOTARY_PROFILE
```

For local testing of an unsigned build, right-click `Tide.app` in Finder and choose **Open** (or remove quarantine on a trusted local copy).

## Build and Verify

Requirements: macOS 15.0 or later, Xcode Command Line Tools, CMake 3.25+, Ninja, Conan 2 and Homebrew Qt 6 (`brew install qt cmake ninja conan`, then `conan profile detect` once).

Debug build and tests:

```sh
conan install . -pr:h conan/macos.profile -of build -s build_type=Debug --build=missing
cmake --preset conan-debug
cmake --build --preset conan-debug
ctest --preset conan-debug
```

Sanitizers (each has its own build tree):

```sh
conan install . -pr:h conan/macos.profile -of build/Asan -s build_type=Debug --build=missing
cmake --preset conan-asan && cmake --build --preset conan-asan && ctest --preset conan-asan
conan install . -pr:h conan/macos.profile -of build/Tsan -s build_type=Debug --build=missing
cmake --preset conan-tsan && cmake --build --preset conan-tsan && ctest --preset conan-tsan
```

Release installer and its checks:

```sh
conan install . -pr:h conan/macos.profile -of build -s build_type=Release --build=missing
scripts/verify_schema.sh
./scripts/package.sh
scripts/verify_bundle.sh --allow-unsigned dist/Tide.app   # --require-signed for a signed build
tests/run_smoke.sh dist/Tide.app/Contents/MacOS/Tide
./scripts/run_bench.sh --preset conan-release --feeds 500 --articles 100000
```

`package.sh` builds, verifies and smoke-tests the app, then writes the disk image to `dist/`.

## Known Limitations

- The installer is unsigned and not notarized (see above).
- There is no automatic update.
- The interface is in English only. `resources/i18n/tide_en.ts` lists strings for translators; the app loads no translation.
- IMAP newsletters: TLS from the first byte (port 993 by default) and password sign-in only, with no OAuth; many providers require an app password. One folder per subscription, opened read-only. One visit reads at most 50 messages and 50 MB, and skips a message over 10 MB. Not tried against a real provider.
- Off until you turn them on: AI features, the local MCP server, sync, publishing and send-to targets.
- Daily backups happen only while Tide is running.
- Feeds on this computer or a private network are refused unless you allow them in Settings.
- Full-text search is within its speed budget up to 100,000 posts only while there is memory to keep the library cached, and is over it at 200,000. Sorting by relevance considers only the newest 5,000 matching posts (see below).
- A site that sends an incomplete certificate chain is refused, though a browser may accept it.
- A server whose IPv6 address does not answer takes about 15 s longer the first time.
- Not yet done: a VoiceOver walkthrough by a person, and the Feeder migration on a signed build.

## Rollback

Tide does not update itself, so keep the previous disk image. Before installing a new version, press **Back up now** and quit Tide. To go back, quit Tide and install the previous app. A version that is older than the database refuses to open it: in `~/Library/Application Support/Tide/`, move `tide.db`, `tide.db-wal` and `tide.db-shm` aside, then copy the snapshot you want from `backups/` to `tide.db`. Changes made after that snapshot are lost. Keychain entries are not part of a snapshot.

## Keyboard Walkthrough

These steps come from the shortcuts and key handling in the code. They have **not** yet been carried out with VoiceOver.

Before starting, turn on **System Settings → Keyboard → Keyboard navigation** so that Tab reaches buttons and switches; for the VoiceOver pass, turn VoiceOver on with `Cmd+F5`.

1. Press `Cmd+N`. Type a site or feed address and press `Return`. Choose a result with the arrow keys, Tab to **Subscribe** and press `Space`.
2. Press `Cmd+I` to import an OPML file instead, if you have one.
3. Tab to the subscriptions list. Move with the arrow keys and press `Return` to open a feed or folder.
4. On the **My folders** tab, `Option+Up` and `Option+Down` move the selected feed or folder. `Shift+F10` opens the menu of the selected row (rename, settings, diagnostics, unsubscribe).
5. Press `j` and `k` for the next and previous post. In the post list, the arrow keys also move, and `Right` and `Left` open and close a group of duplicates.
6. Press `Space` and `Shift+Space` to scroll the post.
7. Press `m` to toggle read, `s` to toggle the star, `o` to open the original in the browser and `e` to toggle the extracted full text.
8. Press `n` to open notes, type, and press `Esc` to close them.
9. Press `t` to tag the post: type a name, move with `Up` and `Down`, press `Return`.
10. Press `l` to listen, and `l` again to pause.
11. Press `/` or `Cmd+F`, type a search and press `Return`. `Esc` clears the field.
12. Press `Shift+A` to mark the list read, then `Cmd+Z` to undo.
13. Press `r` to refresh the current feed and `Cmd+R` to refresh all feeds.
14. Press `1` All posts, `2` Unread, `3` Today, `4` Starred, `5` Briefing, `6` Dashboard. In the briefing, `j`, `k` or the arrows move and `Return` or `o` opens a post.
15. Choose **File → Preferences** from the menu bar, and check that every setting is reachable with Tab.

For each step, note any control VoiceOver announces as unknown or not at all. Shortcuts can be changed in Settings; the keys above are the defaults.

## Performance Benchmarks

Apple M2, 8 GB RAM, macOS 15.8.1, `conan-release`, 500 feeds, synthetic text.

Measured 2026-12-26:

| Measurement | 100,000 posts | 200,000 posts | Budget |
|---|---:|---:|---:|
| Full-text search, 50 queries, p95, file in memory | 25–30 ms | 34–35 ms (over) | 30 ms at 100,000 |
| The same when the Mac has dropped the file from memory | 41–63 ms | 45 ms | — |
| Open, feed list and unread counts, median | 2.2 ms | 3.7 ms | 100 ms |
| Page of 200, worst p95 of All / Unread / Feed / Folder | 7.0 ms | 6.7 ms | 50 ms |
| Scroll 10,000 rows (storage paging) | 22.2 ms | 17.5 ms | 500 ms |
| Ingest 1,000 items with 5 rules, extraction running | 1,377 ms | 1,804 ms | 2,000 ms |
| Resident memory | 154 MB | 178 MB | 500 MB |

On 200,000 posts, off screen with the data cached, the first list is painted in 337–615 ms
(budget 1,500) and the list scrolls at worst 8.5 ms a frame (budget 16). See
`phases/DECISIONS.md` D-023, D-026 and D-027.

## License & Source Code

Tide itself is released under the **MIT License** (see `LICENSE` in the source repository).

Qt 6 is linked **dynamically** under **LGPLv3** so users can inspect or replace the bundled Qt frameworks as permitted by the license. Full third-party license texts (including LGPLv3, GPLv3, libxml2, lexbor, spdlog, and fmt) ship inside the app bundle at `Tide.app/Contents/Resources/licenses/` and are accessible from **About → Third-Party Licenses**.

Source code and build instructions (Conan 2 + CMake + Homebrew Qt 6) are maintained in the Tide repository (`README.md`).
