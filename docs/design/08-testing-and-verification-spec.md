# 08 — Testing, Verification & Benchmark Specification

**Parent baseline:** [docs/architecture.md](../architecture.md) · **Status:** Detailed Design (v1.0)

This specification defines Tide's automated test pyramid, hostile-feed security corpus, local network test harness, synthetic 200k-article performance benchmark, fuzzing targets, and milestone exit gates. **No automated test may access the live internet.**

---

## 1. Test Pyramid & Executables

| Executable / Job | Framework | Scope | Runs In |
|---|---|---|---|
| `tide_tests` (unit) | Catch2 v3 | `tide_core`: `FeedParser`, `HtmlSanitizer`, `prepareHtmlForTextBrowser`, `ReadabilityExtractor`, `RuleEngine`, `canonicalUrlKey`, `articleDuplicateHash`, `SearchQueryParser`, `redactUrlForLog`, date parser | Every commit (`ctest`) |
| `tide_tests` (integration) | Catch2 v3 + temp SQLite + local `QTcpServer` | `MigrationRunner`, `StorageEngine` 2-lane priority, ingest idempotency, FTS5 `integrity-check`, retention + 30d protection, `fetch_log` prune, chunked online backup, `HttpFetcher` (304, gzip, 10 MB abort, redirects, SSRF block, 429), `FetchScheduler`, `FeedFinder`, `OpmlService`, `OutboxWorker`, `PublishService`, `AiService`, `SourceAdapters` | Every commit (`ctest`) |
| `tide_ui_tests` | QtTest (`QT_QPA_PLATFORM=offscreen`) | `MainWindow`, `SidebarModel`, `ArticleListModel` (keyset paging, delta patch, sticky headers), `ReaderView` (async `ImageCache`, dark/light theme), `UndoManager` (10s mark-all-read undo), keyboard shortcuts (`j/k/m/s/o/`), OPML import flow | Every commit (`ctest`) |
| `tide_bench` | Catch2 Benchmark / CLI | Synthetic 500-feed / 200k-article database verifying all §6 performance budgets | Per-milestone (M2, M5) & nightly |
| `tide_fuzz_*` | `libFuzzer` + ASan/UBSan | `fuzz_feed_parser`, `fuzz_html_sanitizer`, `fuzz_opml_import`, `fuzz_search_query` | Nightly CI (≥ 10 min/target) |
| Bundle & VoiceOver gate | Shell script + manual checklist | `Tide.app` `otool -L` clean (executable, `Contents/Frameworks`, `Contents/PlugIns`), `--smoke` launch with wiped env and `TIDE_DATA_DIR` throwaway for the three pragma readbacks, HTTPS smoke, VoiceOver keyboard-only walkthrough | M1, M2, M5 release gates |

**`--smoke` (defined in `01 §4.2`, automated as `bundle_smoke`):** `tide_app --smoke` runs
against a throwaway `TIDE_DATA_DIR`, applies `001_init.sql`, asserts `ENABLE_FTS5 = 1`,
`PRAGMA foreign_keys = 1`, and `PRAGMA trusted_schema = 1`, performs no network I/O, prints
one JSON line, and exits `0`. It is the mechanism every bundle gate below uses to prove the
shipped binary starts and can open its database.

| Gate | Mechanism |
|---|---|
| `bundle-hygiene` | `scripts/verify_bundle.sh` exits `0` (no `/Users/`, `/opt/homebrew/`, `.conan2/`, or `build/` reference; `libqcocoa` + a working TLS backend present) |
| `bundle-smoke` | `Tide.app/Contents/MacOS/Tide --smoke` exits `0` with the JSON line, run with `QT_PLUGIN_PATH`/`DYLD_LIBRARY_PATH` unset |

---

## 2. Adversarial Security & Parsing Corpus (`tests/corpus/`)

All unit tests run deterministically against checked-in corpus fixtures:

### 2.1 Feed Parser Corpus (`tests/corpus/feeds/`)
- Valid baselines: RSS 0.91, RSS 1.0 (RDF + `dc:`/`content:`), RSS 2.0 (`content:encoded`, `media:content`, `<enclosure>`, `<ttl>`), Atom 1.0 (`type="text"`, `type="html"`, `type="xhtml"`, nested `xml:base`), JSON Feed 1.1 (with `authors[]` and `attachments[]`).
- Encoding & dates: UTF-8 BOM, ISO-8859-1 / Windows-1252, malformed UTF-8 recovery, RFC 822 with `EST`/`PDT`, RFC 3339 with fractional ms, missing date (must NOT enter fallback GUID), year-2099 future date (clamped to fetch time).
- Security payloads:
  - `xxe_file_disclosure.xml` (`<!ENTITY xxe SYSTEM "file:///etc/passwd">`) → MUST reject cleanly.
  - `billion_laughs.xml` (nested entity expansion) → MUST reject cleanly in < 50 ms.
  - `cdata_mentions_entity.xml` (article discussing XXE containing `<!ENTITY` inside `<![CDATA[...]]>`) → MUST **succeed** (verifies no naive substring check!).
  - `huge_11mb.xml` → MUST reject with size limit error.
  - `relative_links_xml_base.atom` → MUST resolve all URLs against innermost `xml:base`.

### 2.2 HTML Sanitizer & XSS Golden Corpus (`tests/corpus/html/`)
Each input `.html` has a checked-in `.expected.html` and `.expected.txt` golden file:
- `<script>alert(1)</script>`, `<img src=x onerror=alert(1)>`, `<a href="javascript:alert(1)">`, `<a href="  JaVaScRiPt&#58;alert(1)">`, `<a href="data:text/html,<script>...">`, `<svg onload=alert(1)>`, `<iframe src="https://evil">`, `<style>body{display:none}</style>`, nested malformed tags (`<scr<script>ipt>`), 1×1 tracking pixel removal, `width="999999"` clamping.
- Reader transform golden tests: `<picture><source srcset="..."><img src="..."></picture>`, `<video poster="..." src="...">`, `<audio src="...">`, relative image URL resolution.

### 2.3 OPML Corpus (`tests/corpus/opml/`)
- Real-world Feeder.app export shape (3-level nested folders, duplicate canonical URLs, invalid `javascript:` `xmlUrl` rejected, missing `title` fallback, UTF-8 non-ASCII folder names).

---

## 3. Local Network & Integration Test Harness (`tests/integration/`)

A reusable `LocalHttpFixture` built on `QTcpServer` (bound to `127.0.0.1:0`, `allowLocalhost = true` injected only in test builds):

| Scenario | Verified Behavior |
|---|---|
| Conditional GET (`ETag` / `If-Modified-Since`) | Second fetch returns `304`, updates `last_fetch_at`, inserts 0 rows, does not rewrite FTS5 |
| Gzip response | Transparently decoded without manual `Accept-Encoding` header |
| 25 MB streaming body / gzip bomb | Aborted via `readyRead` around 10 MB with `FetchStatus::TooLarge`; peak RSS stays bounded |
| 301 / 308 permanent redirect | Updates `feed.url` + `feed.url_key`; detects collision if target `url_key` already subscribed |
| Redirect to `file://` or 6-hop redirect loop | Blocked with `BlockedUrl` / `TooManyRedirects` |
| HTTP `429` with `Retry-After: 120` | Schedules `next_fetch_at = now + 120`, does NOT increment 4xx disable counter |
| HTTP `404` × 3 strikes vs HTTP `410` | Disables after 3rd `404` (immediately on `410`); manual refresh re-enables and clears strikes |
| Hard 30 s timeout (trickle server) | Slow-drip server sending 1 byte/sec is aborted at configured deadline (`FetchStatus::Timeout`) |
| Concurrency lane isolation | 6 hung `Background` servers do NOT delay an `Interactive` fetch beyond 100 ms |

---

## 4. Storage & Concurrency Integration Tests

1. **Migration from empty DB:** Applies `001_init.sql` inside `BEGIN IMMEDIATE; ... COMMIT;`, asserts `ENABLE_FTS5 == 1`, `foreign_keys == 1`, `trusted_schema == 1`, `schema_version == '1'`.
2. **Idempotent double-ingest:** Ingesting the same 100-item feed twice produces exactly 100 rows, zero FTS5 trigger re-writes on unchanged rows, and passes `INSERT INTO article_fts(article_fts) VALUES('integrity-check')`.
3. **FTS5 integrity after mutations:** Run `integrity-check` after insert, read toggle, star toggle, note edit, title edit, article delete, and feed cascade delete.
4. **Keyset paging under concurrent writes:** Insert 20 newer articles while paginating pages 1 → 2 → 3 → verify zero skipped or duplicated article IDs.
5. **Two-lane priority:** Queue 20 heavy `Background` batch writes + 1 `Interactive` article query → verify `Interactive` completes before the background backlog drains.
6. **Retention protection:** Verify starred items and unread items with `fetched_at > now - 30d` (even when `published_at` is 2 years old!) survive pruning, and `retention_override = 0` keeps all items.
7. **Chunked online backup:** Run `sqlite3_backup_step` during active writes; verify resulting snapshot opens cleanly and passes `PRAGMA integrity_check` + `article_fts` `integrity-check`.
8. **Shutdown race:** Trigger `close()` while network replies and parse workers are active → zero UAF/deadlocks under ASan/TSan.

---

## 5. Performance Benchmark Suite (`tests/bench/tide_bench.cpp`)

Deterministic generator builds a realistic **500 feeds / 200,000 articles** SQLite database (varying body sizes 2–25 KB, folders, tags, 30% unread, 2% starred) and asserts every budget from [docs/architecture.md §6](../architecture.md):

| Benchmark | Target Budget | Measurement Method |
|---|---|---|
| Cold open + unread count query (500 feeds) | ≤ 100 ms | Median of 10 runs on warm OS cache; cold-start app launch ≤ 1.5 s |
| Keyset page (200 `ArticleListItem` rows) | ≤ 50 ms | p95 across pages 1, 50, 200 (All, Unread, Feed, Recursive Folder) |
| FTS5 query (`bm25` + `snippet`, 200k rows) | ≤ 30 ms p95 | 50 varied queries (single token, phrase, `"C++"`, `feed:` + `is:unread`) |
| Ingest 1,000 items (parse + lexbor sanitize + DB commit) | ≤ 2,000 ms | End-to-end wall clock on Apple Silicon |
| Resident memory (RSS) | ≤ 500 MB | Sampled via `mach_task_basic_info` after scrolling 10k rows & opening 50 articles |

---

## 6. Fuzzing (`tests/fuzz/`)

Built with `-fsanitize=fuzzer,address,undefined` on Clang:
- `fuzz_feed_parser.cpp` → calls `FeedParser::parse(data, meta)`
- `fuzz_html_sanitizer.cpp` → calls `HtmlSanitizer::sanitize(utf8, base)` + `prepareHtmlForTextBrowser()`
- `fuzz_opml_import.cpp` → parses arbitrary bytes via `OpmlService::parseOpml()`
- `fuzz_search_query.cpp` → calls `SearchQueryParser::parse()` + binds against `:memory:` FTS5 DB

**Release gate:** Any crash, ASan/UBSan error, or > 1 s single-input hang is a release blocker.

---

## 7. Milestone Exit Gates Summary

- **M1 Exit:** Conan/Qt build reproducible (`conan.lock`); `tide_core` strictly pure; `tide_tests` unit + local-server integration green; `Tide.app` passes `otool -L` and `--smoke`.
- **M2 Exit:** Full daily-driver tests (folders, tags, FTS5, notifications, sticky headers, async `ImageCache`, notes, undo) green; 500-feed perf pass meets all budgets.
- **M3 Exit:** Rules truth-table tests, duplicate filter tests, extraction corpus quality check, Digest/Dashboard UI tests, and macOS TTS manual test green.
- **M4 Exit:** All 7 source adapters, `OutboxWorker`, `PublishService`, `AiService` (including kill-switch verification), and `FreshRssSyncBackend` pass local mock integration suites.
- **M5 Exit:** Nightly fuzzers clean, 200k-article `tide_bench` passes every budget, VoiceOver walkthrough complete, real Feeder OPML migration dry-run succeeds, notarized `.app` launches cleanly on a clean macOS 13+ user account.
