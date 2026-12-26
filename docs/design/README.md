# Tide — Detailed Design Suite

**Baseline documents:** [architecture.md](../architecture.md) · [feature-scope.md](../feature-scope.md) · [schema.sql](../schema.sql) · [RELEASE.md](../RELEASE.md) · [LINUX.md](../LINUX.md)

Tide is a **100% free, zero-limit, local-first** RSS / Atom / JSON Feed reader for **macOS** and **Linux** (C++17 + Qt 6). No capabilities are gated behind plans, quotas, or subscriptions.

## Document Map & Reading Order

| # | Specification | Scope |
|---|---|---|
| **01** | [01-module-and-build-spec.md](01-module-and-build-spec.md) | Strict CMake DAG, Conan 2 + Qt 6, macOS `.app` bundle & LGPLv3, filesystem paths, `spdlog` redaction, single-instance IPC (Linux equivalents in [LINUX.md](../LINUX.md)) |
| **02** | [02-data-model-and-storage-spec.md](02-data-model-and-storage-spec.md) | Domain & lightweight projection structs, `url_key` canonicalization, migration runner (`001`–`005`), 2-lane priority SQLite engine (`QPromise`/`QFuture`), queries, retention, chunked online backup |
| **03** | [03-network-and-scheduler-spec.md](03-network-and-scheduler-spec.md) | Async `HttpFetcher`, Interactive/Background lanes, streaming 10 MB cap, SSRF & 301/308 redirect rules, `FetchScheduler` state machine & backoff, `FeedFinder`, `FaviconService` |
| **04** | [04-parser-and-sanitizer-spec.md](04-parser-and-sanitizer-spec.md) | Hardened `libxml2` RSS/Atom/JSON Feed parser, `xml:base`, deterministic GUID, single-pass `lexbor` `HtmlSanitizer` + `QTextBrowser` media transform, async `ContentExtractor`, recursive `OpmlService` |
| **05** | [05-ui-and-interaction-spec.md](05-ui-and-interaction-spec.md) | Icon-rail 3-zone Qt Widgets layout, `SidebarModel`, `ArticleListModel` + sticky day headers, async `ReaderPane` + `ImageCache`, 10 s `UndoManager`, dialogs, `SettingsStore`, VoiceOver |
| **06** | [06-platform-macos-spec.md](06-platform-macos-spec.md) | Mockable C++ interfaces + ObjC++ `.mm` bridges (macOS) and CLI/XDG C++17 bridges (Linux, see [LINUX.md](../LINUX.md)) |
| **07** | [07-rules-sources-output-spec.md](07-rules-sources-output-spec.md) | `RuleEngine`, `DuplicateFilter`, `BriefingService`, `DashboardService`, source adapters (YouTube, Mastodon, Bluesky, Telegram, Google News, HTML Scrape, iCal, IMAP), `OutboxWorker` (webhooks/Telegram/SMTP), `PublishService`, `AiService`, `SyncBackend` |
| **08** | [08-testing-and-verification-spec.md](08-testing-and-verification-spec.md) | Catch2 + QtTest pyramid, adversarial XXE/XSS corpus, local `QTcpServer` fixtures, storage concurrency tests, 500-feed/200k-article benchmark harness, `libFuzzer` |
| **09** | [09-feeder-parity-and-ui-reference.md](09-feeder-parity-and-ui-reference.md) | Final 3-zone icon-rail UI layout, extended parity features (CSV, SMTP, Telegram, iCal, AI rules, `--mcp`), and Browser extension entry points |

---

## Requirement Traceability Matrix (All Capabilities Free & Unlimited)

| Capability (`feature-scope.md`) | Design / Code | Primary Schema Table(s) | Verification (`08`) |
|---|---|---|---|
| Unlimited feed subscriptions & autodiscovery | `03 §4`, `05 §7.1` | `feed` | `LocalHttpFixture` + `FeedFinder` |
| Chrome extension (`Tide RSS Clipper`) + Native Messaging | [extensions/tide-chrome/README.md](../../extensions/tide-chrome/README.md), `src/services/native_host.*`, `src/ui/settings/advanced_sections.cpp` | `feed`, `folder` | `native_host` + `single_instance` + Node VM |
| 1-min minimum polling + per-feed override & backoff | `03 §3` | `feed`, `fetch_log` | `FetchScheduler` integration |
| Configurable / unlimited retention + unread protection | `02 §6.1` | `article`, `feed`, `setting` | Storage retention test |
| Recursive OPML import & export | `03 §3.3`, `04 §4` | `folder`, `feed` | OPML corpus + import tests |
| Arbitrary nested folders + unread counts | `02 §5.1–5.2`, `05 §2` | `folder`, `feed`, `article` | Recursive CTE + `SidebarModel` |
| Tags & labels (articles + feeds) | `02 §1`, `05 §2` | `tag`, `article_tag`, `feed_tag` | Tag filter & cascade tests |
| Full-text search + Saved Searches + alerts | `02 §5.3`, `05 §2` | `article_fts`, `saved_search` | FTS5 `integrity-check` + `tide_bench` |
| Virtualized article list, sticky headers & async `ReaderPane` | `04 §2.2`, `05 §3–4`, `09 §2` | `article`, `enclosure` | `tide_shell_tests` + frame timings |
| Explicit read/star + 10 s batch undo | `02 §5.5`, `05 §5` | `article` | `UndoManager` concurrency test |
| Notes & annotations | `02 §5.3`, `05 §4.3` | `article.note`, `article_fts` | FTS5 note search test |
| Full-text extraction (async post-ingest) | `04 §3` | `article.extracted_html` | Extraction integration tests |
| Unlimited local TTS (`AVSpeechSynthesizer` / `spd-say` / `espeak-ng`) | `05 §4.3`, `06 §6`, `src/platform/linux/speech_bridge.cpp` | `article.content_text` | Mock `ISpeechBridge` + platform tests |
| Desktop notifications & quiet hours | `06 §1`, `06 §5`, `src/platform/linux/notification_bridge.cpp` | `article.notified_at`, `feed.notify_new` | Mock `INotificationBridge` |
| Rules & filters engine + editor + `ai_matches` | `07 §1`, `05 §7.1`, `09 §1` | `rule`, `article_tag`, `outbox` | Truth-table + ReDoS + AI rules tests |
| Non-destructive duplicate filter | `02 §2.2`, `07 §2` | `article.hash` | `DuplicateFilter` window tests |
| In-app Briefing / Digest, Local Dashboard & CSV export | `05 §1`, `07 §3`, `09 §1` | `dashboard_widget`, `article` | View + CSV integration tests |
| Source adapters (YouTube/Mastodon/Bluesky/Telegram/GNews/HTML/iCal/IMAP) | `07 §4`, `06 §3`, `09 §1` | `feed.source_kind`, `source_config_json` | Per-adapter mock fixtures |
| Outbox (Webhooks/Slack/Discord/Teams/Telegram/SMTP) | `07 §5`, `06 §3`, `09 §1` | `outbox` + keychain | `OutboxWorker` retry/dead-letter |
| Local static RSS / JSON Feed / HTML publishing | `07 §6`, `09 §1` | `publish_target` | `PublishService` round-trip |
| Opt-in BYO-key AI summaries, translation & selector suggestions | `07 §7`, `06 §3`, `09 §1` | `article_ai` + keychain | Mock OpenAI server + kill-switch |
| Local read-only MCP server (`--mcp`) | `09 §1`, `src/services/mcp_server.*` | `article`, `feed`, `folder` | `mcp_server` tests |
| Optional self-hosted FreshRSS / Google Reader sync | `07 §8`, `06 §3` | `sync_state`, `sync_dirty` + keychain | Mock GReader API conflict test |
| Hostile-feed security (XXE, XSS, SSRF, 10 MB cap) | `01 §6`, `03 §2`, `04 §1–2` | — | Corpus + `libFuzzer` + ASan |
| Single-connection chunked nightly backup | `02 §6.3` | `tide.db` | Online backup integrity test |
