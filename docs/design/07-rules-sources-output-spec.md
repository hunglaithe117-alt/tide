# 07 — Rules, Sources, Output, AI & Sync Specification

**Parent baseline:** [docs/architecture.md](../architecture.md) · **Status:** Detailed Design (v1.0)

Every capability in this specification is **100% free with zero artificial quotas or plan limits** ([feature-scope.md](../feature-scope.md)).

---

## 1. `RuleEngine` (`src/core/rule_engine.*`)

Evaluates unlimited user-defined rules on newly ingested articles inside the parse/CPU step before storage persistence.

### 1.1 Pure Function Contract
```cpp
struct RuleEvaluationContext {
    qint64 feedId = 0;
    QSet<qint64> ancestorFolderIds; // includes direct folder_id and all parents
    QString feedUrlHost;
};

struct RuleAction {
    enum class Kind { MarkRead, Star, AddTag, Notify, Hide, EnqueueWebhook, Stop };
    Kind kind;
    QString arg; // tag name for AddTag, webhook target_key for EnqueueWebhook
};

struct RuleOutcome {
    bool markRead = false;
    bool star = false;
    bool hide = false;
    bool notify = false;
    QSet<QString> tagsToAdd;
    QVector<QString> webhookTargetKeys;
    QVector<qint64> matchedRuleIds;
};

RuleOutcome RuleEngine::evaluate(const ParsedItem& item,
                                 const RuleEvaluationContext& ctx,
                                 const QVector<CompiledRule>& orderedRules);
```

### 1.2 Match JSON Grammar (Schema v1)

```json
{
  "version": 1,
  "all": [
    { "field": "title", "op": "contains", "value": "release", "case_sensitive": false },
    {
      "any": [
        { "field": "content", "op": "matches", "value": "\\bv?\\d+\\.\\d+" },
        { "field": "author",  "op": "equals",  "value": "Core Team" }
      ]
    },
    { "not": { "field": "url", "op": "in_domain", "value": "ads.example.com" } }
  ]
}
```

- **Supported fields:** `title`, `content` (plain text), `author`, `url`, `domain` (extracted host), `has_enclosure`, `word_count`.
- **Supported operators:** `contains`, `not_contains`, `equals`, `starts_with`, `ends_with`, `matches` (PCRE2 via `QRegularExpression`), `in_domain`, `gt`, `lt` (numeric for `word_count`).
- **ReDoS & Depth Safety (D-007):**
  - Reject rule JSON nesting depth > 8 or regex length > 512 chars at save time.
  - Evaluate `matches` against the first 32 KB of `content_text` only.
  - `QRegularExpression` exposes no per-call timeout or step-limit setter in Qt 6.12.1, so the defense is Qt's bundled PCRE2 compiled-in `MATCH_LIMIT`, which aborts catastrophic backtracking as a match error instead of hanging. `DontCaptureOption` is set to reduce backtracking state.
  - Rule evaluation runs on the parse pool under a 25 ms `ruleSlow` watchdog; a rule that trips it is reported in `FeedDiagnosticsDialog` and the article is treated as not matching.
- **Execution order:** Rules matching `scope_type` (`all` OR `folder` in `ctx.ancestorFolderIds` OR `feed == ctx.feedId`) run in `(position ASC, id ASC)`. If a matching rule has `stop = 1` or a `Stop` action, evaluation halts for that article.
- **Action persistence:** Actions that touch the database (`is_read`, `is_starred`, `is_hidden`, `article_tag` inserts, `outbox` inserts) are applied inside the same feed ingest transaction, so a rule can never leave a half-applied article. `NotificationService` delivery runs only **after** `COMMIT` — a rolled-back ingest must not produce a banner for an article that does not exist.

---

## 2. `DuplicateFilter` (`src/services/duplicate_filter.*`)

- Uses `article.hash` ([02-data-model-and-storage-spec.md §2.2](02-data-model-and-storage-spec.md)) and index `idx_article_hash_time (hash, published_at DESC, id DESC) WHERE is_hidden = 0`.
- **Non-destructive:** Originals are NEVER deleted.
- When `reading.collapse_duplicates == true`, list queries group rows sharing an identical `hash` within `reading.duplicate_window_hours` (default 72 h), displaying the earliest (or highest-priority feed) article with a `[+N duplicates]` pill. Clicking the pill expands inline links to all sibling articles (and optionally marks all duplicates read together when reading the primary item).

---

## 3. `BriefingService` & `DashboardService` (`src/services/digest_service.*`, `dashboard_service.*`)

### 3.1 In-App Briefing / Digest ("Today")
- Queries all non-hidden articles published since local midnight (or last 24 h / last 7 d selectable).
- Groups articles by **Folder → Feed** (or by **Tag**), computing per-group counts, highlighting starred/rule-tagged items first, and offering one-click "Mark Group Read" or "Open in Reader".
- Zero external server required; rendered directly in `BriefingView`.

### 3.2 Local Customizable Dashboard
- Backed by `dashboard_widget` table (`kind`: `feed | folder | tag | saved_search | smart_view`, `position`, `column_span` 1–3, `max_items` 1–100).
- Renders a responsive 2–3 column card grid (`DashboardView`), each card showing its title, unread count badge, quick refresh/mark-read buttons, and top `max_items` headlines.
- Drag-and-drop card reordering; unlimited widgets.

---

## 4. `SourceAdapter` Framework (`src/services/sources/`)

Every feed has a `source_kind` (`rss`, `youtube`, `mastodon`, `bluesky`, `telegram`, `google_news`, `html_scrape`, `imap`). Standard RSS/Atom/JSON feeds use `RssAdapter`; additional sources normalize into the **exact same `ParsedFeed` / `ParsedItem`** pipeline (so rules, sanitization, search, TTS, notifications, and publishing work uniformly across ALL sources!):

```cpp
class ISourceAdapter {
public:
    virtual ~ISourceAdapter() = default;
    virtual SourceKind kind() const = 0;
    virtual bool canHandleUrl(const QUrl& url) const = 0;
    virtual QFuture<SourceResolveResult> resolveSubscription(const QString& userInput) = 0;
    virtual QFuture<SourceFetchResult> fetch(const Feed& feed) = 0;
};
```

| Adapter | How It Works (100% Local, Free, Zero Proxy Server) | Config (`source_config_json`) & Auth |
|---|---|---|
| **YouTube** | Resolves `@handle`, `/channel/UC...`, `/playlist?list=...` to official public Atom XML (`youtube.com/feeds/videos.xml?channel_id=...` or `playlist_id=...`). Extracts thumbnail + description + watch link into `ParsedItem`. | `{"channel_id": "..."}` or `{"playlist_id": "..."}`. No API key needed. |
| **Mastodon** | Resolves `@user@instance` or `https://instance/@user` (or hashtag URL) to native `.rss` endpoint (`https://instance/@user.rss` or `/tags/<tag>.rss`). | `{"instance": "...", "handle": "..."}`. Public RSS. |
| **Bluesky** | Resolves handle (`alice.bsky.social` or `bsky.app/profile/...`) via public ATProto `com.atproto.identity.resolveHandle` → DID, then fetches public RSS (`https://bsky.app/profile/<did>/rss`) or `app.bsky.feed.getAuthorFeed` JSON. | `{"did": "did:plc:..."}`. No login required for public feeds. |
| **Telegram** | Fetches public channel web preview (`https://t.me/s/<channel>`), parses `.tgme_widget_message` blocks with `lexbor`, extracts message ID as stable `guid`, text HTML, media thumbnails, and timestamp. | `{"channel": "..."}`. Public channels only; polite rate limit (≥ 15 min). |
| **Google News** | Converts user topic/keyword query + optional language/region (`hl`, `gl`, `ceid`) to Google News RSS URL (`https://news.google.com/rss/search?q=...`). | `{"query": "...", "hl": "en-US", "gl": "US"}`. |
| **HTML Scrape** | Fetches target web page via `HttpFetcher` (≤ 5 MB) and evaluates user-defined CSS selectors using `lexbor` CSS selector engine (`item_selector`, `title_selector`, `link_selector`, `summary_selector`, `date_selector`). Includes interactive "Preview Selectors" tester in `AddFeedDialog`. | `{"item_sel": "...", "title_sel": "...", "link_sel": "...", "date_sel": "..."}`. |
| **IMAP Newsletters** | Minimal local IMAPS (TLS 993) client using `QSslSocket` (`LOGIN`, read-only `EXAMINE <mailbox>`, `UID SEARCH UID <last_uid+1>:*`, `UID FETCH ... (ENVELOPE BODY.PEEK[])`, `LOGOUT`). `EXAMINE` rather than `SELECT` keeps the user's mailbox untouched: no `\Seen` flags are cleared, no unread state changes on the server. Decodes MIME multipart (`text/html` preferred over `text/plain`, quoted-printable/base64, RFC 2047 headers), passes HTML through `HtmlSanitizer`, tracks `last_uid` & `uidvalidity` in `source_config_json`. | `{"host": "...", "port": 993, "username": "...", "mailbox": "INBOX", "uidvalidity": 0, "last_uid": 0}`. Password stored ONLY in macOS Keychain (`imap.<feed_id>`). |

---

## 5. `OutboxWorker` — Webhooks & Chat Integrations (`src/services/outbox_worker.*`)

Enqueued by `RuleEngine` (`EnqueueWebhook`) or manually via Reader **Share → Send to Integration**.

- **Supported kinds:**
  - `slack`: JSON `{"text": "...", "blocks": [...]}` (Incoming Webhook)
  - `discord`: JSON `{"content": "...", "embeds": [{"title", "url", "description", "timestamp"}]}`
  - `teams`: Adaptive Card / MessageCard JSON payload
  - `webhook`: Custom JSON `{"event": "article", "feed": {...}, "article": {...}}` with optional `X-Tide-Signature-256: sha256=<hmac>` using Keychain signing secret.
- **Security:**
  - Destination URLs and HMAC secrets live ONLY in macOS Keychain (`webhook.<target_key>`), never in SQLite `outbox.payload_json` or logs.
  - Require `https://` (optional explicit `allowLocalhost` toggle per target for local Home Assistant / n8n / automation endpoints).
- **Delivery & Retry State Machine:**
  - Single worker timer polls `SELECT ... FROM outbox WHERE status = 'pending' AND next_attempt_at <= ?now ORDER BY next_attempt_at ASC LIMIT 10`.
  - Success (HTTP 2xx): delete `outbox` row.
  - Failure: increment `attempts`; exponential backoff (`30s → 5m → 30m`); if `attempts >= max_attempts` (default 3), mark `status = 'dead'`, store `last_error`, and surface count in `Preferences → Integrations` with one-click "Retry Dead Letter" or "Discard".

---

## 6. `PublishService` — Local Static RSS & HTML Export (`src/services/publish_service.*`)

Replaces cloud hosted publishing with local, zero-cost static generation:

- Configured via `publish_target` rows (`source_kind`: `folder | tag | saved_search | all`, `output_dir`, `format`: `rss | html | both`, `refresh_mode`: `on_change | timer | manual`, `max_items`).
- **Path safety:** Validate `output_dir` via `QFileInfo::canonicalFilePath()`; write ONLY `feed.xml` and `index.html` (plus `style.css`) inside that exact directory using `QSaveFile` (atomic rename, no symlink traversal).
- **Outputs:**
  - `feed.xml`: Valid RSS 2.0 XML (`<channel>`, `<item>`, `<guid>`, `<pubDate>`, CDATA sanitized description).
  - `index.html`: Self-contained static HTML page with embedded light/dark CSS and sanitized article list/excerpts (ready for local preview, GitHub Pages, rsync, or Syncthing).
- `on_change` mode debounces regeneration by 30 seconds after ingest deltas affecting the target scope.

---

## 7. `AiService` — Opt-In BYO-Key Summaries & Translation (`src/services/ai_service.*`)

- **Strict opt-in & global kill-switch:** Default `ai.enabled = false`. When disabled, all AI UI controls are hidden and `AiService` refuses every call immediately with zero network traffic.
- **Zero quotas, zero vendor lock-in:** Speaks standard OpenAI Chat Completions API (`POST <base_url>/v1/chat/completions`), compatible with local servers (Ollama, LM Studio, llama.cpp `allowLocalhost = true`) and remote providers (OpenAI, Anthropic proxy, OpenRouter, Gemini OpenAI-compat). API key stored in Keychain (`ai.api_key`, optional for local Ollama).
- **Actions (user-triggered per article):**
  - `summarize(articleId)`: sends title + truncated `content_text` (max 16k chars) → caches Markdown summary in `article_ai(kind='summary', target_lang='')`.
  - `translate(articleId, targetLang)`: sends title + sanitized text → caches in `article_ai(kind='translation', target_lang=targetLang)`.
- Cached results are reused instantaneously on revisit with an explicit "Regenerate" button.

---

## 8. `SyncBackend` — Optional Self-Hosted Multi-Device Sync (`src/services/sync/`)

- **Default:** `NullSyncBackend` (100% local, zero network traffic).
- **Optional adapter:** `FreshRssSyncBackend` implementing the standard **Google Reader API** (`/accounts/ClientLogin`, `/reader/api/0/subscription/list`, `/reader/api/0/stream/contents/reading-list`, `/reader/api/0/edit-tag`).
- **Conflict resolution:**
  - Subscriptions: unioned by `url_key` (explicit local unsubscribe sends `subscription/edit?ac=unsubscribe`).
  - Read / Star state: local mutations append to `sync_dirty`; `push()` batches `edit-tag` calls (`user/-/state/com.google/read`, `starred`) before `pull()`; newest `read_at` timestamp wins on conflict; sync cursor stored in `sync_state`.
  - Credentials stored strictly in Keychain (`sync.token`).

---

## 9. Acceptance Criteria

- [ ] `RuleEngine` passes truth-table unit tests for all fields, operators, `all`/`any`/`not` trees, `stop`, and ReDoS timeout protection.
- [ ] `DuplicateFilter` groups cross-feed duplicates within the configured window without deleting any row.
- [ ] Each `SourceAdapter` (YouTube, Mastodon, Bluesky, Telegram, Google News, HTML Scrape, IMAP) converts mocked fixtures into valid `ParsedFeed` items with stable GUIDs.
- [ ] `OutboxWorker` retries failed webhooks 3 times with backoff, moves permanent failures to `dead`, and never writes webhook URLs to SQLite or logs.
- [ ] `PublishService` emits valid RSS 2.0 XML (parseable by `FeedParser` itself!) and self-contained HTML atomically via `QSaveFile`.
- [ ] `AiService` works against a local mock OpenAI-compatible `QTcpServer`, caches into `article_ai`, and performs zero network I/O when `ai.enabled == false`.
