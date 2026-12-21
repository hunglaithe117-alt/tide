# Tide — Architecture Design (v0.2, reconciled baseline)

A 100% free, zero-limit, local-first RSS/Atom/JSON Feed reader for macOS, written in C++17 with Qt 6.

**Status:** Reconciled baseline (v0.2) backed by full Detailed Design specifications in [docs/design/README.md](design/README.md).
- Feature specification (free & unlimited): [feature-scope.md](feature-scope.md)
- Verified SQLite baseline schema: [schema.sql](schema.sql)

---

## 1. Context

`/Applications/Feeder.app` is **feeder.co 5.4.2**, an iPadOS React Native app (`feeder.co-ios`) running on macOS whose state lives in feeder.co's cloud and gates features behind Free/Plus/Pro plans. Tide reimplements the entire local reading, automation, source-adaptation, and export capability set **100% free with zero artificial limits**, importing Feeder subscriptions cleanly via OPML.

## 2. Goals, Non-Goals, and Constraints

**Goals**
- Zero-account, zero-server, zero-paywall reading: unlimited feeds, 1-minute polling, configurable/unlimited retention, full-text search over all articles and notes, nested folders, tags, rules, duplicate filtering, full-text extraction, digest/dashboard, TTS, source adapters, webhooks, static publishing, and optional BYO-key AI / self-hosted sync.
- Fast at scale (500+ feeds / 200k+ articles): instant startup, virtualized lists, indexed keyset pagination, FTS5 search, strict memory bounds.
- Hostile-feed security: conditional GET, streaming size limits, SSRF guards, safe XML parsing, `lexbor` allowlist HTML sanitization, Keychain secret storage.

**Non-Goals**
- Feeder cloud sync/accounts, hosted multi-user SaaS, team billing/SSO, Tide-hosted newsletter or web servers, mobile apps.

**Constraints**
- C++17, Qt 6 (Widgets UI), macOS 13+ (Apple Silicon primary).
- Build: Conan 2 + CMake (ADR-007).
- Licensing: Qt 6 dynamically linked under LGPLv3; `libxml2` (MIT), `lexbor` (Apache-2.0), `SQLite` (public domain), `spdlog` (MIT), `Catch2` (BSL-1.0).

## 3. System Context

```
                 ┌──────────────────────────────────────────────────┐
                 │                    Tide.app                      │
                 │                                                  │
  user ────────► │  Qt Widgets UI ──► services ──► storage / net    │
                 │        │               │              │          │
                 │        │               ▼              ▼          │
                 │        │             core (pure)   platform/mac  │
                 └────────┼──────────────────────────────┼──────────┘
                          │                              │
                          ▼                              ▼
            RSS/Atom/JSON · Web/IMAP/APIs     macOS (UNUserNotification,
            Webhooks · BYO AI · FreshRSS       Keychain, AVSpeech, Power)
```

## 4. Layered Architecture & Strict Dependency DAG

Unlike the v0.1 linear chain, `core` is strictly a **pure leaf library** with zero UI, Network, or SQLite dependencies. CMake targets enforce this acyclic graph:

```
                   ┌──────────────┐
                   │   tide_app   │  (main, AppController, single-instance)
                   └──────┬───────┘
                          │
                   ┌──────▼───────┐
                   │   tide_ui    │  (Widgets, models, delegates, ReaderView)
                   └──────┬───────┘
                          │
                   ┌──────▼───────┐
                   │tide_services │  (Scheduler, Ingest, Search, Rules, Extractor,
                   └─┬───┬───┬───┬┘   OPML, Digest, Dashboard, Sources, Outbox,
                     │   │   │   │    Publish, AI, Sync, Undo, Settings)
          ┌──────────┘   │   │   └──────────┐
          ▼              ▼   ▼              ▼
   ┌─────────────┐ ┌───────────┐ ┌────────────────┐
   │tide_storage │ │ tide_net  │ │ tide_platform  │
   │  (SQLite3)  │ │(QtNetwork)│ │(macOS ObjC++)  │
   └──────┬──────┘ └─────┬─────┘ └────────┬───────┘
          │              │                │
          └──────────┬───┴────────────────┘
                     ▼
              ┌──────────────┐
              │  tide_core   │  (Domain types, FeedParser, HtmlSanitizer,
              │ (QtCore only │   ContentExtractor core, RuleEvaluator,
              │ +libxml2+lex)│   URL/date/hash utils, Settings schema)
              └──────────────┘
```

**Enforcement rules:**
- `tide_core` links ONLY `Qt6::Core`, `LibXml2::LibXml2`, `lexbor::lexbor_static`, `spdlog::spdlog` — never `Qt6::Gui`, `Qt6::Widgets`, `Qt6::Network`, or `SQLite3`.
- `tide_storage` links `tide_core` + `SQLite::SQLite3`.
- `tide_net` links `tide_core` + `Qt6::Network`.
- `tide_platform` implements abstract C++ interfaces declared in `tide_core`/`tide_services` via Objective-C++ (`.mm`): `NotificationBridge`, `PowerAndActivityBridge`, `KeychainBridge`, `LoginItemBridge`, `DockBadgeBridge`, `SpeechBridge`. Deep links and `.opml` opens arrive as `QFileOpenEvent` and need no bridge (`06 §7`).

## 5. Threading & Runtime Invariants

- **UI Thread (Main):** Widgets, item models, `ReaderView`, settings cache. Zero synchronous DB or network calls.
- **Network Thread:** Single `QNetworkAccessManager` with two priority lanes (Interactive: Add Feed, FeedFinder, Reader Images, AI user trigger; Background: Feed Scheduler, Extraction, Outbox, Favicon). Streaming `readyRead` enforces the 10 MB body cap during reception.
- **Parse/CPU Pool (`QThreadPool`, max 4):** `FeedParser`, single-pass `lexbor` `HtmlSanitizer` (HTML + plain text + media transform), `ContentExtractor` HTML scoring, `RuleEngine` evaluation. Receives immutable `std::shared_ptr<const QByteArray>`.
- **Storage Thread (ADR-004):** Single `sqlite3*` connection on one dedicated `QThread` with a **two-lane priority command queue** (Interactive UI reads/actions preempt Background ingest/retention). Async contract standardized on `QPromise<T>` / `QFuture<T>::then(receiver, ...)`.
- **Async Post-Ingest Extraction:** `ContentExtractor` NEVER blocks per-feed ingestion. Feed ingest commits first; truncated articles are enqueued to a bounded, per-host rate-limited post-ingest extraction worker.
- **Single-Connection Nightly Backup:** Uses `sqlite3_backup_step()` in bounded idle page chunks on the storage thread (preserving ADR-004 with no second connection and no WAL checkpoint stall), with disk-space check and 3-snapshot rotation.
- **Shutdown Order:** Stop scheduler/sources/extractor/outbox/AI → set storage `closing` (reject new commands) → abort in-flight replies on network thread → `parsePool.waitForDone()` → drain accepted storage commands → checkpoint & close DB.

## 6. Performance Budgets

| Scenario | Budget |
|---|---|
| Cold start to interactive | ≤ 1.5 s (last view restored) |
| Feed list with 500 feeds + unread counts | ≤ 100 ms |
| Article list page (200 lightweight rows) | ≤ 50 ms |
| Scroll (10k-row list) | 60 fps |
| FTS5 query (100k articles) | ≤ 30 ms p95 |
| Ingest 1k items | ≤ 2 s parse + store |
| Resident memory (500 feeds / 200k articles) | ≤ 500 MB |
| Image cache | 200 MB disk LRU (configurable) |

## 7. Decision Log (ADRs)

- **ADR-001 — Qt Widgets, not QML:** Data-dense desktop UX, native menus, `QListView` virtualization, VoiceOver accessibility, smaller bundle.
- **ADR-002 — Direct `sqlite3` via Conan (with FTS5 asserted at startup), not QtSql.**
- **ADR-003 — `libxml2` for XML, `lexbor` for HTML5 sanitization, plain-text extraction, and Readability scoring.** (`QTextDocument` is banned off the UI thread.)
- **ADR-004 — Single storage thread & single SQLite connection** with 2-lane priority queue and chunked `sqlite3_backup_step()` idle backups.
- **ADR-005 — Local-first, 100% free & unlimited, OPML migration contract, optional self-hosted sync.**
- **ADR-006 — Native macOS Objective-C++ bridges** for `UNUserNotificationCenter`, `NSWorkspace`/idle/lock, Keychain, `SMAppService`, Dock badge, `AVSpeechSynthesizer`, and `tide://` deep links.
- **ADR-007 — Conan 2 + CMake; Qt 6 from Homebrew:** Conan 2 manages and pins the C/C++ libraries (`sqlite3/3.55.0` with `ENABLE_FTS5`, `libxml2/2.15.4`, `lexbor/3.0.0`, `spdlog/1.17.0`, plus `catch2/3.16.1` as a test requirement); Qt 6.12.x (Core, Gui, Widgets, Network, Concurrent, Test) comes from Homebrew (`brew install qt`, `/opt/homebrew/opt/qt`) through an explicit `CMAKE_PREFIX_PATH` and is linked dynamically for LGPLv3 compliance. **Reason:** the build host has Command Line Tools only (Apple clang 16.0.0, no full Xcode), so a Conan Qt source build is impossible, and ConanCenter Qt binaries target apple-clang 17; a single Homebrew-managed Qt install keeps one Qt 6.12.1 tree on the machine (D-018, superseding the Official Qt installer choice in D-002). `cmake/TideQtPrefix.cmake` fails configuration when `Qt6Core_DIR` resolves outside `TIDE_QT_PREFIX`, and `verify_bundle.sh` still rejects any `/opt/homebrew` path inside the shipped bundle.
  *Rejected alternative:* ConanCenter `qt/6.12.1` (`shared=True`, qtbase-only) behind a time-boxed 2-hour spike resolving the apple-clang 16→17 mismatch. Rejected because resolving it requires a toolchain this host cannot install through CLT, and a `compatibility.py` mapping would link binaries built by a compiler the host cannot reproduce.
- **ADR-008 — Distribution: Developer ID, hardened runtime, not sandboxed (v1):** Ship a notarized `.app` and a notarized `.dmg`, signed with a Developer ID Application certificate under the hardened runtime. The app is **not** sandboxed in v1, so `PublishService` writes to user-chosen output directories and Finder `.opml` opens work without security-scoped bookmarks (`07 §6`, `01 §4.2`, `01 §7`). Sandboxing becomes mandatory before any Mac App Store attempt, and that attempt also has to introduce bookmarks for both paths.

## 8. Detailed Design Index

All implementation-level specifications live in [`docs/design/`](design/README.md):
1. [01 — Module, Build & Distribution Spec](design/01-module-and-build-spec.md)
2. [02 — Data Model & Storage Spec](design/02-data-model-and-storage-spec.md)
3. [03 — Network, Scheduler & Discovery Spec](design/03-network-and-scheduler-spec.md)
4. [04 — Parser, Sanitizer, Extractor & OPML Spec](design/04-parser-and-sanitizer-spec.md)
5. [05 — UI, Reader & Interaction Spec](design/05-ui-and-interaction-spec.md)
6. [06 — macOS Platform Bridges Spec](design/06-platform-macos-spec.md)
7. [07 — Rules, Sources, Output, AI & Sync Spec](design/07-rules-sources-output-spec.md)
8. [08 — Testing, Verification & Benchmark Spec](design/08-testing-and-verification-spec.md)
