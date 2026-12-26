# Tide — Architecture Design (v0.3, Tide 0.1.0)

A 100% free, zero-limit, local-first RSS/Atom/JSON Feed reader for **macOS** and **Linux**, written in C++17 with Qt 6.

**Status:** Implemented (Tide 0.1.0).
- Feature specification (free & unlimited): [feature-scope.md](feature-scope.md)
- Detailed design specs: [design/README.md](design/README.md)
- Verified SQLite baseline schema: [schema.sql](schema.sql) (migrations `001`–`005` in `resources/migrations/`)
- Release notes & benchmarks: [RELEASE.md](RELEASE.md)
- Linux build & packaging guide: [LINUX.md](LINUX.md)
- Chrome extension guide: [../extensions/tide-chrome/README.md](../extensions/tide-chrome/README.md)

---

## 1. Context

Tide reimplements the full local reading, automation, source-adaptation, publishing, and browser-clipping capability set **100% free with zero artificial limits** (no accounts, no cloud sync requirement, no subscription tiers), importing existing Feeder subscriptions cleanly via OPML.

## 2. Goals, Non-Goals, and Constraints

**Goals**
- Zero-account, zero-server, zero-paywall reading: unlimited feeds, 1-minute polling, configurable/unlimited retention, FTS5 full-text search over all articles and notes, nested folders, tags, rules, duplicate filtering, full-text extraction, digest/dashboard, TTS, source adapters, webhooks/email/Telegram outbox, static RSS/Atom/JSON/HTML publishing, CSV export, opt-in BYO-key AI, optional local read-only MCP server (`--mcp`), optional self-hosted sync, and the **Tide RSS Clipper** Chrome extension (works both live via IPC and headlessly when Tide is closed).
- Fast at scale (500+ feeds / 200k+ articles): instant startup, virtualized lists, indexed keyset pagination, FTS5 search, strict memory bounds (see measured benchmarks in [RELEASE.md](RELEASE.md)).
- Hostile-feed security: conditional GET, streaming size limits, SSRF guards, safe XML parsing, `lexbor` allowlist HTML sanitization, OS keychain / Secret Service secret storage, and redacted logs.

**Non-Goals**
- Proprietary cloud sync/accounts, hosted multi-user SaaS, team billing/SSO, Tide-hosted newsletter or web servers, mobile apps.

**Constraints**
- C++17, Qt 6 (Widgets UI).
- **macOS 15.0+** (Apple Silicon primary; Homebrew Qt 6 + Conan 2; `Tide.app` bundle with `Tide.icns`).
- **Linux** (system Qt 6 + Conan 2; XDG paths, `.tar.gz`/`.deb` packaging, `.desktop` entry, `tide://` MIME handler).
- Licensing: Qt 6 dynamically linked under LGPLv3; `libxml2` (MIT), `lexbor` (Apache-2.0), `SQLite` (public domain), `spdlog` (MIT), `fmt` (MIT), `Catch2` (BSL-1.0).

## 3. System Context

```
   Chrome Ext. ──(Native Messaging)──┐
                                     ▼
  user ────────► ┌────────────────────────────────────────────────────┐
                 │                 Tide (macOS / Linux)               │
                 │                                                    │
                 │  Qt Widgets UI ──► services ──► storage / net      │
                 │        │               │              │            │
                 │        │               ▼              ▼            │
                 │        │          core (pure)   platform/{mac,     │
                 └────────┼──────────────────────────────linux}───────┘
                          │                                │
                          ▼                                ▼
            RSS/Atom/JSON · Web/IMAP/iCal/APIs    macOS: Keychain, UNUserNotification,
            Webhooks/SMTP · BYO AI · FreshRSS       SMAppService, AVSpeech, Dock badge
            Local MCP (--mcp, stdio read-only)    Linux: secret-tool, notify-send,
                                                    XDG autostart, spd-say/espeak-ng
```

## 4. Layered Architecture & Strict Dependency DAG

`core` is strictly a **pure leaf library** with zero UI, Network, or SQLite dependencies. CMake targets enforce this acyclic graph on both macOS and Linux:

```
                   ┌──────────────┐
                   │   tide_app   │  (main, AppController, single-instance,
                   └──────┬───────┘   --native-host, --mcp, --import-opml, --smoke)
                          │
                   ┌──────▼───────┐
                   │   tide_ui    │  (Icon-rail 3-zone Widgets UI, models,
                   └──────┬───────┘   ReaderPane, Settings incl. Browser extension)
                          │
                   ┌──────▼───────┐
                   │tide_services │  (Scheduler, Ingest, Search, Rules, Extractor,
                   └─┬───┬───┬───┬┘   OPML, CSV, Briefing, Dashboard, Sources, Outbox,
                     │   │   │   │    Publish, AI, Sync, Undo, Settings,
                     │   │   │   │    NativeHostHandler, McpServer, SingleInstance)
          ┌──────────┘   │   │   └──────────┐
          ▼              ▼   ▼              ▼
   ┌─────────────┐ ┌───────────┐ ┌────────────────────┐
   │tide_storage │ │ tide_net  │ │tide_platform_iface │
   │  (SQLite3)  │ │(QtNetwork)│ │  + mac / linux     │
   └──────┬──────┘ └─────┬─────┘ └─────────┬──────────┘
          │              │                 │
          └──────────┬───┴─────────────────┘
                     ▼
              ┌──────────────┐
              │  tide_core   │  (Domain types, FeedParser, HtmlSanitizer,
              │ (QtCore only │   ContentExtractor core, RuleEvaluator,
              │ +libxml2+lex)│   iCal/MIME/scrape parsers, Settings schema)
              └──────────────┘
```

**Enforcement rules:**
- `tide_core` links ONLY `Qt6::Core`, `LibXml2::LibXml2`, `lexbor::lexbor_static`, `spdlog::spdlog` — never `Qt6::Gui`, `Qt6::Widgets`, `Qt6::Network`, `SQLite3`, or a platform backend.
- `tide_storage` links `tide_core` + `SQLite::SQLite3`.
- `tide_net` links `tide_core` + `Qt6::Network`.
- `tide_platform_iface` holds pure C++ `Q_OBJECT` interfaces (`INotificationBridge`, `IPowerAndActivityBridge`, `IKeychainBridge`, `ILoginItemBridge`, `IDockBadgeBridge`, `ISpeechBridge`).
- `tide_platform_mac` (ObjC++ `.mm`, macOS only) and `tide_platform_linux` (pure C++17 + `Qt6::Core`, Linux) implement those interfaces; only `tide_app` (and platform tests) link the concrete platform target.
- `tide_ui` may link `Qt6::Gui`/`Qt6::Widgets`, never `SQLite::SQLite3`.

## 5. Browser Extension & Headless CLI Modes

- **Chrome Native Messaging (`--native-host`):** `extensions/tide-chrome` (MV3, pinned ID `eojdfdhnlipeejekipgciaedpfciafam`) scans active tabs (including Chrome XML/JSON viewers, YouTube, Reddit, GitHub, and on-demand injection into already-open tabs). Each one-shot `chrome.runtime.sendNativeMessage("app.tide.reader", ...)` launches `tide-native-host`:
  - **App running (`mode: "app"`):** forwards framed JSON RPC over `SingleInstanceGuard`'s local IPC socket (`QLocalServer`) so `Library::addFeed()` updates the sidebar and triggers fetching immediately.
  - **App closed (`mode: "direct"`):** opens `tide.db` under the single-instance lock with silent logging (`stderr = 0 B`, binary-clean `stdout`), inserts the feed via `Transaction` + `LibraryRepository::placeFeed()`, and exits cleanly so the lock is released immediately.
- **Local MCP Server (`--mcp`):** read-only stdio server, disabled until enabled in Settings (`mcp.enabled`).
- **OPML CLI (`--import-opml=<path>`)** and **Smoke check (`--smoke`)**: headless single-instance execution.

## 6. Threading & Runtime Invariants

- **UI Thread (Main):** Widgets, item models, `ReaderPane`, settings cache. Zero synchronous DB or network calls.
- **Network Thread:** Single `QNetworkAccessManager` with two priority lanes (Interactive vs Background). Streaming `readyRead` enforces the 10 MB body cap during reception.
- **Parse/CPU Pool (`QThreadPool`, max 4):** `FeedParser`, single-pass `lexbor` `HtmlSanitizer`, `ContentExtractor` scoring, `RuleEngine` evaluation. Receives immutable `std::shared_ptr<const QByteArray>`.
- **Storage Thread (ADR-004):** Single `sqlite3*` connection on one dedicated `QThread` with a **two-lane priority command queue** (Interactive UI reads/actions preempt Background ingest/retention). Async contract standardized on `QPromise<T>` / `QFuture<T>::then(receiver, ...)`.
- **Async Post-Ingest Extraction:** Feed ingest commits first; truncated articles are enqueued to a bounded, per-host rate-limited extraction worker.
- **Single-Connection Nightly Backup:** Chunked `sqlite3_backup_step()` on the storage thread (no second connection, no WAL checkpoint stall), disk-space check, `F_FULLFSYNC` on APFS / `fsync` on Linux, atomic `rename(2)`, and 3-snapshot rotation.
- **Shutdown Order:** Stop scheduler/sources/extractor/outbox/publish/sync/TTS → set storage `closing` → abort in-flight replies → `parsePool.waitForDone()` → drain accepted storage commands → checkpoint & close DB.

## 7. Performance Budgets

| Scenario | Budget | Measured (100k / 200k, macOS) |
|---|---|---|
| Open, feed list (500 feeds) + unread counts | ≤ 100 ms | 2.2 ms / 3.7 ms |
| Article list page (200 lightweight rows) | ≤ 50 ms | 7.0 ms / 6.7 ms |
| Scroll 10,000 rows (storage paging) | ≤ 500 ms | 22.2 ms / 17.5 ms |
| FTS5 query (50 queries, p95, cached) | ≤ 30 ms at 100k | 25–30 ms / 34–35 ms |
| Ingest 1,000 items (5 rules + extraction) | ≤ 2,000 ms | 1,377 ms / 1,804 ms |
| Resident memory (500 feeds / 200k articles) | ≤ 500 MB | 154 MB / 178 MB |

See [RELEASE.md](RELEASE.md) for full methodology and cold-cache measurements.

## 8. Key Architectural Decisions (ADRs)

- **ADR-001 — Qt Widgets, not QML:** Data-dense desktop UX, native menus, virtualized `QListView`, VoiceOver/accessibility, compact bundle.
- **ADR-002 — Direct `sqlite3` via Conan (with FTS5 asserted at startup), not QtSql.**
- **ADR-003 — `libxml2` for XML, `lexbor` for HTML5 sanitization, plain-text extraction, and Readability scoring.** (`QTextDocument` is banned off the UI thread.)
- **ADR-004 — Single storage thread & single SQLite connection** with 2-lane priority queue and chunked `sqlite3_backup_step()` idle backups.
- **ADR-005 — Local-first, 100% free & unlimited, OPML migration contract, optional self-hosted sync.**
- **ADR-006 — Cross-platform bridges behind `tide_platform_iface`:** native Objective-C++ on macOS (`tide_platform_mac`), lightweight CLI/XDG C++17 bridges on Linux (`tide_platform_linux`, zero extra `Gui`/`DBus` deps).
- **ADR-007 — Conan 2 + CMake; dynamic Qt 6:** Conan 2 pins `sqlite3/3.55.0` (FTS5 enabled), `libxml2/2.15.4`, `lexbor/3.0.0`, `spdlog/1.17.0`, and `catch2/3.16.1`. On macOS, Qt 6 comes from Homebrew (`/opt/homebrew/opt/qt`, enforced by `cmake/TideQtPrefix.cmake`); on Linux, system Qt 6 is discovered automatically.
- **ADR-008 — Distribution:** On macOS, `scripts/package.sh` builds a self-contained `Tide.app` and DMG (unsigned/ad-hoc by default, or Developer ID + hardened runtime + notarization via `scripts/notarize.sh`; not sandboxed in v1 so `PublishService` and OPML opens work without security-scoped bookmarks). On Linux, `scripts/package_linux.sh` produces `.tar.gz` (and `.deb` when `dpkg-deb` is available), and `scripts/install_linux.sh` installs to `~/.local/` with `.desktop`, hicolor icons, `tide://` MIME registration, and Chrome host setup.

## 9. Detailed Design Index

1. [01 — Module, Build & Distribution Spec](design/01-module-and-build-spec.md)
2. [02 — Data Model & Storage Spec](design/02-data-model-and-storage-spec.md)
3. [03 — Network, Scheduler & Discovery Spec](design/03-network-and-scheduler-spec.md)
4. [04 — Parser, Sanitizer, Extractor & OPML Spec](design/04-parser-and-sanitizer-spec.md)
5. [05 — UI, Reader & Interaction Spec](design/05-ui-and-interaction-spec.md)
6. [06 — macOS Platform Bridges Spec](design/06-platform-macos-spec.md) (Linux equivalents documented in [LINUX.md](LINUX.md))
7. [07 — Rules, Sources, Output, AI & Sync Spec](design/07-rules-sources-output-spec.md)
8. [08 — Testing, Verification & Benchmark Spec](design/08-testing-and-verification-spec.md)
9. [09 — Feeder Parity & UI Reference](design/09-feeder-parity-and-ui-reference.md)
