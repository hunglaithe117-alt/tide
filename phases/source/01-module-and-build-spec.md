# 01 — Module, Build & Distribution Specification

**Parent baseline:** [docs/architecture.md](../architecture.md) · **Status:** Detailed Design (v1.0)

This specification defines the exact repository layout, CMake target graph, Conan 2 build strategy, macOS bundle packaging, filesystem layout, logging/redaction, and single-instance lifecycle.

---

## 1. Repository & Source Layout

```
rss-reader/
├── CMakeLists.txt
├── CMakePresets.json
├── conanfile.py
├── conan.lock
├── cmake/
│   ├── TideWarnings.cmake           # -Wall -Wextra -Wpedantic -Wconversion
│   ├── TideMacBundle.cmake          # Info.plist, rpath, plugin copy, otool gate
│   └── Info.plist.in
├── resources/
│   ├── resources.qrc
│   ├── migrations/
│   │   └── 001_init.sql             # Exact copy of verified docs/schema.sql
│   ├── icons/                       # AppIcon.icns + PNG toolbar/sidebar icons (@1x/@2x)
│   └── styles/                      # Base QSS token templates (light/dark)
├── src/
│   ├── core/                        # Pure C++17 + Qt6::Core + libxml2 + lexbor + spdlog
│   ├── storage/                     # SQLite3 single-thread engine, migrations, repositories
│   ├── net/                         # QNetworkAccessManager fetcher, rate limiter, SSRF guard
│   ├── platform/
│   │   ├── interfaces/              # Pure abstract C++ headers (mockable)
│   │   └── mac/                     # Objective-C++ (.mm) macOS framework bridges
│   ├── services/                    # Scheduler, Ingest, Search, Rules, Extractor, OPML,
│   │                                # Digest, Dashboard, Sources, Outbox, Publish, AI, Sync,
│   │                                # ImageCache, Favicon, Undo, Settings
│   ├── ui/                          # MainWindow, Sidebar, ArticleList, ReaderView, Dialogs
│   └── app/                         # main.cpp, AppController, SingleInstanceGuard
├── tests/
│   ├── unit/                        # Catch2 tests for core, rules, query builders
│   ├── integration/                 # Catch2 + temp SQLite + QTcpServer tests
│   ├── ui/                          # QtTest offscreen UI smoke tests
│   ├── bench/                       # 500-feed / 200k-article synthetic perf benchmark
│   ├── fuzz/                        # libFuzzer harnesses (parser, sanitizer)
│   └── corpus/                      # Golden feeds, XXE/XSS payloads, OPML fixtures
└── docs/
    ├── architecture.md
    ├── feature-scope.md
    ├── schema.sql
    └── design/                      # Detailed Design specifications (01..08)
```

---

## 2. Strict CMake Target Dependency Graph

CMake physically enforces the acyclic layered architecture so forbidden includes fail at link/compile time:

```cmake
cmake_minimum_required(VERSION 3.25)
project(tide VERSION 0.1.0 LANGUAGES CXX OBJCXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
```

| Target | Type | Public / Private Links | Strict Prohibitions |
|---|---|---|---|
| `tide_core` | `STATIC` | `PUBLIC Qt6::Core spdlog::spdlog` · `PRIVATE LibXml2::LibXml2 lexbor::lexbor_static` | MUST NOT link `Qt6::Gui`, `Qt6::Widgets`, `Qt6::Network`, `SQLite3`, or Objective-C++ frameworks. |
| `tide_platform_iface` | `STATIC` | `PUBLIC tide_core` | Pure C++ abstract headers (`src/platform/interfaces/`); compiles the `Q_OBJECT` bridge headers so AUTOMOC emits their meta-object code for every consumer. Zero `.mm` sources. |
| `tide_platform_mac` | `STATIC` | `PUBLIC tide_platform_iface` · `PRIVATE -framework UserNotifications -framework Security -framework ServiceManagement -framework AppKit -framework AVFoundation -framework CoreGraphics` | Compiled as `OBJCXX` with `-fobjc-arc`. |
| `tide_storage` | `STATIC` | `PUBLIC tide_core` · `PRIVATE SQLite::SQLite3` | Owns all `sqlite3.h` includes. Never includes UI or Network headers. |
| `tide_net` | `STATIC` | `PUBLIC tide_core Qt6::Network` | Owns all `QNetworkAccessManager` / `QNetworkReply` includes. |
| `tide_services` | `STATIC` | `PUBLIC tide_core tide_storage tide_net tide_platform_iface Qt6::Concurrent` | Orchestrates domain workflows; never links `Qt6::Widgets` or `Qt6::Gui`. OPML parsing/emitting is `QXmlStreamReader`/`QXmlStreamWriter`, which live in `Qt6::Core`, so no `Qt6::Xml` link is required. |
| `tide_ui` | `STATIC` | `PUBLIC tide_services Qt6::Widgets Qt6::Gui` | Owns all widgets, item models, delegates, `ReaderView`, dialogs. |
| `tide_app` | `MACOSX_BUNDLE` | `PRIVATE tide_ui tide_platform_mac` | Entry point (`main.cpp`), `AppController`, `resources.qrc`. |
| `tide_tests` | `EXECUTABLE` | `PRIVATE tide_services Catch2::Catch2WithMain` | Headless unit & integration tests (no `Qt6::Widgets` needed). |
| `tide_ui_tests` | `EXECUTABLE` | `PRIVATE tide_ui tide_platform_iface Qt6::Test` | Runs under `QT_QPA_PLATFORM=offscreen` with mock platform bridges. |
| `tide_bench` | `EXECUTABLE` | `PRIVATE tide_ui Catch2::Catch2WithMain` | Synthetic 500-feed / 200k-article benchmark (`08 §6`). Built and run against `conan-release` only — Debug timings are not evidence. |

**Gui boundary for images (D-004):** `QImage`, `QImageReader`, and `QPixmap` are Gui-only, so decoding never crosses into `tide_services`. `FaviconService` and `ImageCache` fetch and cache raw bytes in `tide_services`; `tide_ui` decodes them behind `IIconDecoder` (`src/ui/icon_decoder_qt.*`, 64×64 PNG) and the reader's image decoder (≤ 1600 px). `tide_tests` stays Gui-free as a result.

> **Prototype migration note:** The existing exploratory `src/core/html_utils.cpp` includes `<QTextDocument>` (from `Qt6::Gui`). Under this target graph, that code will not compile in `tide_core` and is replaced by `lexbor` DOM text extraction (see [04-parser-and-sanitizer-spec.md](04-parser-and-sanitizer-spec.md)).

---

## 3. Conan 2 & Qt 6 Dependency Resolution (ADR-007)

### 3.1 Dependency Manifest (`conanfile.py`)

Core non-Qt dependencies are always managed by Conan 2 and pinned in `conan.lock`:
- `sqlite3/3.55.0` with `sqlite3/*:enable_fts5=True`
- `libxml2/2.15.4`
- `lexbor/3.0.0`
- `spdlog/1.17.0`
- `catch2/3.16.1` (`test_requires`; promote to `requires` if Conan consumer mode skips it)

### 3.2 Qt 6 Sourcing (resolved in phase 0 — ADR-007, D-002; source amended by D-018)

The 2-hour Conan-Qt spike this section used to prescribe is **closed**. ConanCenter's prebuilt
macOS arm64 Qt 6.12.1 is compiled with Apple Clang 17 while this machine's CLT is Apple Clang
16, and a Conan Qt source build is impossible with Command Line Tools alone (no full Xcode).

Resolution, recorded in `architecture.md` §7 ADR-007 and D-002 (Qt source amended by D-018):

- Conan 2 manages the five C/C++ libraries (`sqlite3/3.55.0` with FTS5, `libxml2/2.15.4`,
  `lexbor/3.0.0`, `spdlog/1.17.0`, `catch2/3.16.1`).
- Qt 6.12.1 comes from **Homebrew** (`brew install qt`) at `/opt/homebrew/opt/qt`, supplied
  through `TIDE_QT_PREFIX` / `CMAKE_PREFIX_PATH`.
- `cmake/TideQtPrefix.cmake` fails configuration when the resolved `Qt6Core_DIR` lies outside
  `TIDE_QT_PREFIX`, so a stale cache or second Qt tree cannot be linked silently.
  `macdeployqt` copies the Qt frameworks and plugins into the bundle;
  `scripts/normalize_bundle_qt.sh` rewrites framework install names macdeployqt leaves
  pointing at Homebrew and drops plugins whose optional Qt modules were not deployed.
  `otool -L` and `verify_bundle.sh` still reject any `/opt/homebrew` path inside the shipped
  `Tide.app`.
- LGPLv3 dynamic linking is satisfied by the Homebrew build plus the
  `About → Third-Party Licenses` dialog (T5.6c).

### 3.3 Startup Runtime Invariants

Immediately after opening SQLite in `Database::open()`, assert all three invariants or fail launch with a fatal diagnostic dialog:
```sql
SELECT sqlite_compileoption_used('ENABLE_FTS5'); -- must return 1
PRAGMA foreign_keys;                              -- must return 1
PRAGMA trusted_schema;                            -- must return 1
```

`trusted_schema` is a feature-enable check, not a security property: it is SQLite's default (`1`) and hardened builds that ship with `SQLITE_OMIT_FTS5`-style restrictions can compile it out. It is asserted because FTS5 shadow-table triggers are skipped when it is `0`, which would silently drop search-index updates; `ENABLE_FTS5` carries the security weight.

---

## 4. macOS App Bundle & Distribution (`cmake/TideMacBundle.cmake`)

### 4.1 `Info.plist` Baseline
- `CFBundleName`: `Tide`
- `CFBundleIdentifier`: `app.tide.reader`
- `LSMinimumSystemVersion`: `13.0`
- `NSHighResolutionCapable`: `true`
- `CFBundleURLTypes`: registers scheme `tide://` (deep links `tide://article/<id>`, `tide://feed/<id>`, `tide://subscribe?url=<encoded>`)
- `CFBundleDocumentTypes`: declares `opml` (`public.xml`) as an alternate handler, so Finder can open an exported `.opml` in Tide; the file arrives as a `QFileOpenEvent` path (`01 §7`)
- `NSUserNotificationAlertStyle`: `alert`

### 4.2 Dynamic Libraries, Plugins & Verification Gate
- **LGPLv3 compliance:** Qt 6 MUST be dynamically linked. Bundle `About → Third-Party Licenses` with LGPLv3 text, Qt version string, and dynamic library relinking notice alongside MIT/Apache-2.0/BSL-1.0 notices.
- **Required Qt plugins in `Tide.app/Contents/PlugIns/`:**
  - `platforms/libqcocoa.dylib`
  - `styles/libqmacstyle.dylib` (if built as plugin)
  - `imageformats/libqjpeg.dylib`, `libqgif.dylib`, `libqwebp.dylib` (if available; PNG/BMP built into QtGui)
  - `tls/libqsecuretransportbackend.dylib` or `libqopensslbackend.dylib` (verify HTTPS works inside bundled `.app`!)
- **Deployment verification script (M1 & M5 gate):**
  1. Run `macdeployqt` (or `install_name_tool` + `BundleUtilities` fallback for Conan dylib layout).
  2. Set rpath `@executable_path/../Frameworks`.
  3. Assert `otool -L` on `Tide.app/Contents/MacOS/*`, `Contents/Frameworks/**/*.dylib`, **and `Contents/PlugIns/**/*.dylib`** contains **zero** `/Users/`, `/opt/homebrew/`, `.conan2/`, or `build/` absolute paths. Plugin dylibs are copied by `macdeployqt` *after* the executable is rewritten, and are the most common place a build-tree path leaks into a signed bundle.
  4. Assert the required plugins exist: `Contents/PlugIns/platforms/libqcocoa.dylib` and a TLS backend (`libqsecuretransportbackend.dylib` or `libqopensslbackend.dylib`).
  5. Launch `Tide.app` cleanly with cleared `QT_PLUGIN_PATH` / `DYLD_LIBRARY_PATH` environment variables and run the `--smoke` contract below.
- **`--smoke` startup contract (M1, M5, `08 §1`):** `Tide.app/Contents/MacOS/Tide --smoke` opens a database under `TIDE_DATA_DIR` (a throwaway directory), applies `001_init.sql`, asserts `ENABLE_FTS5 = 1`, `PRAGMA foreign_keys = 1`, and `PRAGMA trusted_schema = 1`, performs **zero network I/O**, prints exactly one JSON line `{"smoke":"ok","schema_version":"1","db":"<path>"}`, and exits `0`. Any failed assertion prints a diagnostic to stderr and exits non-zero.
- **Signing & Notarization (M5):** `codesign --options runtime --timestamp --sign "Developer ID Application: ..."` → `xcrun notarytool submit --wait` → `xcrun stapler staple`. Repeat for the shipped `.dmg`: sign the disk image, submit it, staple it, and verify with `spctl --assess` on a clean account.

---

## 5. macOS Filesystem Layout

All paths derive from `QStandardPaths` (overridable via `TIDE_DATA_DIR` / `TIDE_DB_PATH` for tests):

| Purpose | Standard macOS Path | Notes |
|---|---|---|
| Primary SQLite DB | `~/Library/Application Support/Tide/tide.db` | Accompanied by `-wal` and `-shm` |
| Single-instance lock | `~/Library/Application Support/Tide/tide.lock` | `QLockFile` with stale-lock detection |
| Nightly DB backups | `~/Library/Application Support/Tide/backups/tide-YYYYMMDD-HHMMSS.db` | Rotate keep last 3 snapshots |
| Reader image cache | `~/Library/Caches/Tide/images/` | 200 MB disk LRU (configurable) |
| Diagnostic logs | `~/Library/Logs/Tide/tide.log` | Rotating 5 MB × 3 files |
| Secrets | macOS Keychain (`service = "app.tide.reader"`) | Webhook URLs, IMAP passwords, AI keys, Sync tokens |

---

## 6. Structured Logging & Secret Redaction (`spdlog`)

- **Sinks:** Rotating file sink (`~/Library/Logs/Tide/tide.log`, 5 MB max, 3 backups) + stderr sink in Debug builds.
- **Format:** `[%Y-%m-%d %H:%M:%S.%e] [%l] [t:%t] [%n] %v` (named loggers per subsystem: `app`, `net`, `parse`, `db`, `sched`, `rules`, `sync`, `ai`, `ui`).
- **Default level:** `info` in Release, `debug` in Debug; runtime adjustable via `Preferences → Advanced → Log Level` (plus "Reveal Log Folder" button).
- **Mandatory Redaction Rules:**
  - Never log Keychain secret values, `Authorization` headers, API keys, IMAP passwords, or full webhook URLs (log only `target_key` + redacted host `https://hooks.slack.com/***`).
  - Strip URL userinfo (`user:pass@host`) and query tokens (`token=`, `key=`, `sig=`, `auth=`) via a centralized `core::redactUrlForLog(const QUrl&)` helper before logging any URL.

---

## 7. Single-Instance Lifecycle & Deep-Link IPC

1. At startup, `SingleInstanceGuard` acquires `QLockFile` (`tide.lock`, stale timeout 0 using PID check).
2. If another Tide instance is already running:
   - Connect to `QLocalServer` socket (`tide-ipc-<uid>`).
   - Send any command-line URL/file argument (e.g. `tide://article/42` or `.opml` path) or `"ACTIVATE"`.
   - Exit cleanly with code `0`.
3. Primary instance listens on `QLocalServer` AND handles macOS `QFileOpenEvent` (`tide://...` and `.opml` opens), raising `MainWindow` and routing through `NavigationRouter`.

---

## 8. Acceptance Criteria

- [ ] `tide_core` compiles and links `tide_tests` with zero `Qt6::Gui`, `Qt6::Widgets`, `Qt6::Network`, or `SQLite3` dependencies.
- [ ] Clean build succeeds via `cmake --preset` from a fresh checkout using pinned `conan.lock`.
- [ ] Bundled `Tide.app` passes `otool -L` hygiene check, HTTPS fetch check, and `--smoke` launch with clean environment variables.
- [ ] `redactUrlForLog()` unit tests prove credentials and query secrets never appear in log output.
- [ ] Launching a second instance activates the first window without corrupting SQLite WAL files.
