# 03 — Network, Scheduler & Discovery Specification

**Parent baseline:** [docs/architecture.md](../architecture.md) · **Status:** Detailed Design (v1.0)

This specification defines `HttpFetcher`, concurrency lanes, streaming size enforcement, SSRF/redirect rules, `FetchScheduler`, `FeedFinder`, `FaviconService`, and macOS power/idle coordination.

---

## 1. `HttpFetcher` (`src/net/http_fetcher.*`)

### 1.1 Thread Ownership & Concurrency Lanes

`HttpFetcher` is a `QObject` living exclusively on a dedicated `NetworkThread` (`QThread`), owning a single `QNetworkAccessManager` (HTTP/2 connection pooling, system proxy via `QNetworkProxyFactory::setUseSystemConfiguration(true)`).

To prevent background polling from stalling user actions, requests are split into **two independent concurrency lanes**:

| Lane | Purpose | Global Max Concurrent | Per-Host Max |
|---|---|---|---|
| `Interactive` | Add Feed, manual Refresh, `FeedFinder`, Reader `ImageCache` loads, manual Extract, AI user trigger | 6 | 2 |
| `Background` | `FetchScheduler` periodic polling, OPML batch sync, auto `ContentExtractor`, `FaviconService`, `OutboxWorker` | 6 | 1 |

### 1.2 Async Request / Result Contract

```cpp
namespace tide::net {

enum class FetchLane { Interactive, Background };

// Call-site intent. URL policy is derived from this rather than from a bare bool, so every
// request states why it is allowed to reach a private address.
enum class FetchKind {
    Feed,        // scheduler poll or manual feed refresh
    Discovery,   // Add Feed landing page and FeedFinder probes
    Image,       // reader image
    Favicon,     // feed icon
    Extraction,  // full-text article extraction
    Outbox,      // Slack / Discord / Teams / custom webhook delivery
    Ai,          // BYO-key summary or translation call
    Sync         // FreshRSS Google Reader API
};

struct FetchRequest {
    qint64 requestId = 0;       // assigned by caller/fetcher
    FetchLane lane = FetchLane::Background;
    FetchKind kind = FetchKind::Feed;
    QUrl url;
    QByteArray method = "GET";  // GET | POST | HEAD
    QString etag;               // -> If-None-Match
    QString lastModified;       // -> If-Modified-Since
    QString acceptHeader;
    QByteArray postBody;
    QMap<QByteArray, QByteArray> extraHeaders;
    qint64 maxBytes = 10 * 1024 * 1024; // 10 MB feeds, 2 MB discovery, 5 MB images, 256 KB favicons
    int hardTimeoutMs = 30'000;
    int maxRedirects = 5;
    bool allowLocalhost = false; // true ONLY for user-configured local AI / webhook / test server
};

enum class FetchStatus {
    Ok,             // 200..299
    NotModified,    // 304
    HttpError,      // 4xx / 5xx
    NetworkError,   // DNS, connect, TLS, reset
    Timeout,        // hard deadline exceeded
    TooLarge,       // exceeded maxBytes during streaming read
    TooManyRedirects,
    BlockedUrl,     // invalid scheme or SSRF-blocked target
    Canceled
};

struct FetchResult {
    qint64 requestId = 0;
    FetchStatus status = FetchStatus::NetworkError;
    int httpStatus = 0;
    QUrl requestedUrl;
    QUrl finalUrl;              // post-redirect URL (used as xml:base and 301/308 update)
    bool permanentRedirect = false; // true if ALL redirects in chain were 301/308
    QString contentType;
    QString etag;
    QString lastModified;
    std::optional<qint64> retryAfterSeconds;
    std::shared_ptr<const QByteArray> body; // immutable zero-copy handoff to parse pool
    qint64 bytesRead = 0;
    qint64 durationMs = 0;
    QString errorMessage;
};

class HttpFetcher : public QObject {
    Q_OBJECT
public:
    QFuture<FetchResult> fetch(FetchRequest req);
    void cancel(qint64 requestId); // queued onto NetworkThread -> reply->abort()
    void abortAll();               // called during shutdown
};

} // namespace tide::net
```

`FetchKind` fixes the two policies that were previously implied by prose:

- **Downgrade policy (`03 §2`, T2.2):** `Outbox`, `Ai`, and `Sync` refuse an HTTPS→HTTP redirect. Feed, discovery, image, favicon, and extraction fetches may follow one, and log it at `warn` with the redacted URL.
- **`allowLocalhost` scope:** honoured only for `Ai` and `Outbox` (user-configured local Ollama / webhook endpoints) and for the integration test fixture. Any other kind setting it `true` is a call-site bug: asserted in Debug, rejected as `BlockedUrl` and logged in Release.

### 1.3 Streaming Size Cap, Compression, Timeouts & Retries

1. **Compression:** Do **NOT** manually set `Accept-Encoding` — `QNetworkAccessManager` automatically negotiates and decodes `gzip`/`deflate` (and `br` if enabled in Qt build).
2. **Streaming `readyRead` cap (anti-gzip-bomb):**
   - Never call `reply->readAll()` only at `finished()`.
   - Connect `QNetworkReply::readyRead`: read chunks into a pre-bounded buffer (`QByteArray` capped at `req.maxBytes`).
   - The instant `accumulated.size() + chunk.size() > req.maxBytes`, immediately call `reply->abort()`, clear the buffer, and resolve with `FetchStatus::TooLarge`.
   - Also inspect `Content-Length` header on `metaDataChanged`: if declared size `> req.maxBytes`, abort before downloading the body.
3. **Hard Deadline + Inactivity Timeout:**
   - Set `request.setTransferTimeout(15'000)` (inactivity timeout).
   - Start a single-shot `QTimer(req.hardTimeoutMs)` on `NetworkThread`; on fire, abort the reply and return `FetchStatus::Timeout`.
4. **User-Agent:** `Tide/0.1 (+local; macOS)` (configurable per-adapter only if required).
5. **Transient connection reset retry:** If `reply->error() == QNetworkReply::RemoteHostClosedError` with `bytesRead == 0` and `method == "GET"`, automatically retry once after 500 ms jitter.

---

## 2. Redirect Handling & SSRF Protection (`src/net/url_guard.*`)

Because Tide's threat model assumes malicious feeds and hostile HTML:

1. **Scheme enforcement:** Only `http` and `https` allowed. Reject `file://`, `ftp://`, `data://`, `gopher://`, etc. before issuing any request AND on every redirect hop (`QNetworkReply::redirected`).
2. **Manual redirect validation:** Set `QNetworkRequest::ManualRedirectPolicy` so `HttpFetcher` intercepts every 301/302/303/307/308 hop:
   - Re-validate scheme + SSRF rules on the target URL.
   - Check redirect count `<= req.maxRedirects` (default 5).
   - Track host changes in `RateLimiter` (release old host slot, respect new host politeness).
   - Track `permanentRedirect = true` if every hop was 301 or 308.
   - Strip `Authorization` / `If-None-Match` / `If-Modified-Since` when redirecting across origins.
   - Never allow HTTPS → HTTP downgrade on `OutboxWorker`, `AiService`, or `SyncBackend` requests.
3. **SSRF / Private IP Guard (when `allowLocalhost == false`):**
   - Reject literal IP hosts or resolved addresses in loopback (`127.0.0.0/8`, `::1`), link-local / cloud metadata (`169.254.0.0/16`, `fe80::/10`), and unspecified (`0.0.0.0`, `::`).
   - Block RFC1918 private LAN (`10.0.0.0/8`, `172.16.0.0/12`, `192.168.0.0/16`, `fc00::/7`) for untrusted image/feed URLs unless the user enables `network.allow_local_feeds = true` in Preferences (for self-hosted LAN RSS bridges).

---

## 3. `FetchScheduler` (`src/services/fetch_scheduler.*`)

### 3.1 Tick & Selection State Machine

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Paused : ScreenLocked & Idle>=10m OR SystemSleep OR Offline
    Paused --> CatchUp : Wake / Unlock / Online
    CatchUp --> Dispatching : Select bounded batch (max 20)
    Idle --> Dispatching : 15s Timer Tick
    Dispatching --> Idle : Slots full or no due feeds
    Dispatching --> Fetching : Per-host free & Bg slots < 6
    Fetching --> Parsing : HTTP 200
    Fetching --> Reschedule : HTTP 304 / Error
    Parsing --> Persisting : ParsedFeed ready
    Persisting --> Reschedule : Tx committed + deltas emitted
```

- **Tick interval:** 15 seconds (`QTimer`).
- **Due query:**
  ```sql
  SELECT id, url, url_key, source_kind, source_config_json,
         etag, last_modified, ttl_minutes, poll_interval_minutes, error_count
  FROM feed
  WHERE disabled = 0 AND next_fetch_at <= ?now
  ORDER BY next_fetch_at ASC
  LIMIT 32;
  ```
- **In-flight deduplication:** `QSet<qint64> inFlightFeedIds_` prevents scheduling the same feed twice (including when user triggers manual Refresh while a background fetch is running).
- **Host serialization:** `PerHostTracker` enforces at most 1 active `Background` request per canonical host (`QUrl::host().toLower()`), plus a minimum 1-second politeness gap between consecutive requests to the same host.

### 3.2 Effective Interval & Backoff Table

- **Effective base interval (seconds):**
  `effectiveMin = std::max(feed.pollIntervalMinutes.value_or(globalDefaultMin), feed.ttlMinutes.value_or(0))`
  Clamped to `[1, 1440]` minutes (default `globalDefaultMin = 30`, user-configurable down to `1`).
- **Success (HTTP 200 or 304):**
  - `error_count = 0`, `last_error = NULL`
  - `next_fetch_at = now + effectiveMin * 60 + jitter(±5%)`
- **Permanent Redirect (HTTP 301 / 308) on feed fetch:**
  - Compute `newKey = canonicalUrlKey(result.finalUrl)`.
  - If `newKey != feed.urlKey`:
    - If no other feed owns `newKey`: update `feed.url = finalUrl`, `feed.url_key = newKey`.
    - If another feed already owns `newKey`: keep existing `url_key`, log a conflict notice, and surface an actionable banner in Feed Diagnostics ("This feed permanently moved to an already-subscribed URL — merge or remove duplicate").
- **Rate Limited / Unavailable (HTTP 429 or 503):**
  - Parse `Retry-After` (delta seconds or RFC 1123 HTTP-date), clamp to `[60 s, 24 h]`.
  - Do NOT increment 4xx strike-disable counter; schedule `next_fetch_at = now + retryAfter`.
- **Transient Error (NetworkError, Timeout, HTTP 5xx, ParseError):**
  - Increment `error_count`.
  - Backoff schedule by `error_count`: `1 → 5m`, `2 → 10m`, `3 → 30m`, `4 → 2h`, `>=5 → 6h` (with `±20%` uniform jitter).
  - Feed stays enabled; UI shows warning badge after `error_count >= 2`.
- **Client Permanent Error (HTTP 400, 401, 403, 404, 410):**
  - HTTP `410 Gone`: disable immediately (`disabled = 1`, `last_error = "HTTP 410 Gone"`).
  - Other 4xx: increment `error_count`; at `error_count >= 3`, set `disabled = 1` (feed stays visible in sidebar with red error badge + diagnostics tooltip).
  - Manual user Refresh clears `disabled = 0`, resets `error_count = 0`, and clears `etag`/`last_modified` (force full fetch).

### 3.3 OPML Bulk Import Pacing & Wake Catch-Up

- **OPML Import:** Newly imported feeds receive staggered `next_fetch_at`: feeds `0..19` due immediately (`now`), feeds `20..39` due at `now + 15s`, `40..59` at `now + 30s`, etc. (20 feeds per batch). This prevents network stampedes and keeps UI interactive during 500-feed imports.
- **Sleep / Screen-Lock / Idle Pause:** Subscribes to `PowerAndActivityBridge` ([06-platform-macos-spec.md](06-platform-macos-spec.md)).
  - Pause ticks when system is sleeping OR (`screenLocked && idleSeconds >= 600`).
  - On wake/unlock, wait 5 seconds for Wi-Fi/DNS to stabilize, then dispatch due feeds in bounded batches of 20 spaced by 15 s.

---

## 4. `FeedFinder` Autodiscovery (`src/services/feed_finder.*`)

When a user pastes a URL into `AddFeedDialog`:
1. Fetch URL on `Interactive` lane (`maxBytes = 2 MB`, `hardTimeoutMs = 15s`).
2. Try `FeedParser::parse()` directly — if valid RSS/Atom/JSON Feed, return `[DirectCandidate]`.
3. Otherwise parse HTML with `lexbor` and collect all `<link rel="alternate">` elements whose `type` is one of:
   - `application/rss+xml`
   - `application/atom+xml`
   - `application/feed+json`
   - `application/json` (only if `href` hints feed)
   Resolve relative `href` against `finalUrl` (respecting `<base href>`).
4. Also check registered `SourceAdapter::canHandle(url)` (e.g., YouTube channel URL, Mastodon profile, Bluesky handle, Telegram channel — see [07-rules-sources-output-spec.md](07-rules-sources-output-spec.md)).
5. If `<link>` yields zero candidates, probe common paths in parallel (max 4): `/feed`, `/feed.xml`, `/rss.xml`, `/atom.xml`, `/index.xml`, `/feed.json`.
6. **Verification rule:** Every discovered candidate MUST be fetched and validated by `FeedParser::parse()` before returning as a selectable `DiscoveredFeed{url, title, format, itemCount}`.

---

## 5. `FaviconService` (`src/services/favicon_service.*`)

- Triggered on `Background` lane when a feed has `icon_blob IS NULL` or `now - icon_fetched_at > 14 days`.
- Candidate order: (1) `feed.icon_url` from RSS `<image>` / Atom `<icon>` / JSON Feed `icon`; (2) `<link rel="icon|apple-touch-icon">` from `feed.site_url`; (3) `<site_origin>/favicon.ico`.
- Constraints: `maxBytes = 256 KB`, conditional GET with `feed.icon_etag`, validate decoded image via `QImageReader` (on UI/icon utility helper or raw PNG/ICO header validation; resize to max `64×64` PNG before storing in `feed.icon_blob` to keep DB compact).

---

## 6. Acceptance Criteria

- [ ] `HttpFetcher` aborts a simulated 25 MB / gzip-bomb stream within ≤ 10.5 MB transferred and returns `FetchStatus::TooLarge`.
- [ ] `Interactive` requests complete without waiting when all 6 `Background` slots are occupied by slow servers.
- [ ] Redirect to `file:///etc/passwd` or `http://127.0.0.1/` is blocked with `FetchStatus::BlockedUrl`.
- [ ] HTTP 304, 429 (`Retry-After`), 410, 3-strike 404, and 5xx exponential backoff match state-machine transitions under local `QTcpServer` integration tests.
- [ ] `FeedFinder` discovers feeds from `<link rel="alternate">` and fallback `/atom.xml` paths and rejects non-feed HTML pages.
