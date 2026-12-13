# Tide — Detailed Design Suite

**Baseline documents:** [architecture.md](../architecture.md) · [feature-scope.md](../feature-scope.md) · [schema.sql](../schema.sql)

Tide is a **100% free, zero-limit, local-first** RSS / Atom / JSON Feed reader for macOS (C++20 + Qt 6). No capabilities are gated behind plans, quotas, or subscriptions.

## Document Map & Reading Order

| # | Specification | Scope |
|---|---|---|
| **01** | [01-module-and-build-spec.md](01-module-and-build-spec.md) | Strict CMake DAG, Conan 2 + Qt 6 spike/fallback, macOS `.app` bundle & LGPLv3, filesystem paths, `spdlog` redaction, single-instance IPC |
| **02** | [02-data-model-and-storage-spec.md](02-data-model-and-storage-spec.md) | Domain & lightweight projection structs, `url_key` canonicalization, migration runner, 2-lane priority SQLite engine (`QPromise`/`QFuture`), verified `EXPLAIN QUERY PLAN` queries, retention, chunked online backup |
| **03** | [03-network-and-scheduler-spec.md](03-network-and-scheduler-spec.md) | Async `HttpFetcher`, Interactive/Background lanes, streaming 10 MB cap, SSRF & 301/308 redirect rules, `FetchScheduler` state machine & backoff, `FeedFinder`, `FaviconService` |
| **04** | [04-parser-and-sanitizer-spec.md](04-parser-and-sanitizer-spec.md) | Hardened `libxml2` RSS/Atom/JSON Feed parser, `xml:base`, deterministic GUID, single-pass `lexbor` `HtmlSanitizer` + `QTextBrowser` media transform, async `ContentExtractor`, recursive `OpmlService` |
| **05** | [05-ui-and-interaction-spec.md](05-ui-and-interaction-spec.md) | 3-pane Qt Widgets layout, `SidebarModel`, `ArticleListModel` + sticky day headers, async `ReaderView` + `ImageCache`, 10 s `UndoManager`, `CommandRegistry`, dialogs, `SettingsStore`, VoiceOver |
| **06** | [06-platform-macos-spec.md](06-platform-macos-spec.md) | Mockable C++ interfaces + ObjC++ `.mm` bridges (`UNUserNotificationCenter`, sleep/lock/idle, Keychain, `SMAppService`, Dock badge, `AVSpeechSynthesizer`, `tide://` URLs) |
| **07** | [07-rules-sources-output-spec.md](07-rules-sources-output-spec.md) | `RuleEngine`, `DuplicateFilter`, `BriefingService`, `DashboardService`, 7 `SourceAdapter` specs (YouTube, Mastodon, Bluesky, Telegram, Google News, HTML Scrape, IMAP), `OutboxWorker`, `PublishService`, `AiService`, `SyncBackend` |
| **08** | [08-testing-and-verification-spec.md](08-testing-and-verification-spec.md) | Catch2 + QtTest pyramid, adversarial XXE/XSS corpus, local `QTcpServer` fixtures, storage concurrency tests, 500-feed/200k-article benchmark harness, `libFuzzer`, milestone gates |

---

## Requirement Traceability Matrix (All Capabilities Free & Unlimited)

| Capability (`feature-scope.md`) | Detailed Design Section | Primary Schema Table(s) | Verification (`08`) |
|---|---|---|---|
| Unlimited feed subscriptions & autodiscovery | `03 §4`, `05 §7.1` | `feed` | `LocalHttpFixture` + `FeedFinder` |
| 1-min minimum polling + per-feed override & backoff | `03 §3` | `feed`, `fetch_log` | `FetchScheduler` integration |
| Configurable / unlimited retention + 30d unread protection | `02 §6.1` | `article`, `feed`, `setting` | Storage retention test |
| Recursive OPML import & export (Feeder migration) | `03 §3.3`, `04 §4` | `folder`, `feed` | OPML corpus + Feeder dry-run |
| Arbitrary nested folders + unread counts | `02 §5.1–5.2`, `05 §2` | `folder`, `feed`, `article` | Recursive CTE + `SidebarModel` |
| Tags & labels (articles + feeds) | `02 §1`, `05 §2` | `tag`, `article_tag`, `feed_tag` | Tag filter & cascade tests |
| Full-text search over all articles & notes + Saved Searches | `02 §5.3`, `05 §2` | `article_fts`, `saved_search` | FTS5 `integrity-check` + `tide_bench` |
| Virtualized article list, sticky headers & async `ReaderView` | `04 §2.2`, `05 §3–4` | `article`, `enclosure` | `tide_ui_tests` + 60 fps scroll |
| Explicit read/star + 10 s batch undo | `02 §5.5`, `05 §5` | `article` | `UndoManager` concurrency test |
| Notes & annotations | `02 §5.3`, `05 §4.3` | `article.note`, `article_fts` | FTS5 note search test |
| Full-text extraction (async post-ingest) | `04 §3` | `article.extracted_html` | Extraction corpus quality check |
| Unlimited local TTS (`AVSpeechSynthesizer`) | `05 §4.3`, `06 §6` | `article.content_text` | Mock `ISpeechBridge` + macOS test |
| Native macOS notifications & quiet hours | `06 §1`, `06 §5` | `article.notified_at`, `feed.notify_new` | Mock `INotificationBridge` |
| Rules & filters engine + editor | `07 §1`, `05 §7.1` | `rule`, `article_tag`, `outbox` | Truth-table + ReDoS unit tests |
| Non-destructive duplicate filter | `02 §2.2`, `07 §2` | `article.hash` | `DuplicateFilter` window tests |
| In-app Briefing / Digest & Local Dashboard | `05 §1`, `07 §3` | `dashboard_widget`, `article` | `tide_ui_tests` view tests |
| 7 Source adapters (YouTube/Mastodon/Bluesky/Telegram/GNews/HTML/IMAP) | `07 §4`, `06 §3` | `feed.source_kind`, `source_config_json` | Per-adapter mock fixtures |
| Webhooks / Slack / Discord / Teams outbox | `07 §5`, `06 §3` | `outbox` + Keychain | `OutboxWorker` retry/dead-letter |
| Local static RSS 2.0 + HTML publishing | `07 §6` | `publish_target` | `PublishService` round-trip |
| Opt-in BYO-key AI summaries & translation | `07 §7`, `06 §3` | `article_ai` + Keychain | Mock OpenAI server + kill-switch |
| Optional self-hosted FreshRSS / Google Reader sync | `07 §8`, `06 §3` | `sync_state`, `sync_dirty` + Keychain | Mock GReader API conflict test |
| Hostile-feed security (XXE, XSS, SSRF, 10 MB cap) | `01 §6`, `03 §2`, `04 §1–2` | — | Corpus + `libFuzzer` + ASan |
| Single-connection chunked nightly backup | `02 §6.3` | `tide.db` | Online backup integrity test |
