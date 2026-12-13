# 04 — Parser, Sanitizer, Extractor & OPML Specification

**Parent baseline:** [docs/architecture.md](../architecture.md) · **Status:** Detailed Design (v1.0)

This specification defines `FeedParser`, `HtmlSanitizer` (single-pass `lexbor` sanitizer + plain-text extractor + `QTextBrowser` media transform), async post-ingest `ContentExtractor`, and `OpmlService`. Every component in `tide_core` is strictly thread-safe and free of `Qt6::Gui` / `Qt6::Widgets`.

---

## 1. `FeedParser` (`src/core/feed_parser.*`)

### 1.1 Input & Format Sniffing

```cpp
struct HttpMeta {
    QUrl finalUrl;      // post-redirect URL (root xml:base)
    QString contentType;
};

struct ParseResult {
    bool ok = false;
    QString format;     // "rss2" | "rss1" | "atom1" | "json1"
    ParsedFeed feed;
    QString error;
};

ParseResult FeedParser::parse(const QByteArray& body, const HttpMeta& meta);
```

1. Reject `body.isEmpty()` or `body.size() > 10 * 1024 * 1024`.
2. Strip UTF-8 BOM (`0xEF 0xBB 0xBF`) before sniffing first non-whitespace byte.
3. Sniff JSON Feed if first non-space byte is `{` OR `contentType` contains `feed+json` / `json`; otherwise parse as XML.
4. **Charset decoding:**
   - JSON Feed is UTF-8 per spec (`QJsonDocument::fromJson`).
   - XML: extract optional `charset=` from HTTP `Content-Type` header and pass as `encoding` hint to `libxml2` (`xmlReadMemory(..., encoding, options)`), letting `libxml2` handle UTF-8, UTF-16, ISO-8859-1, Windows-1252, and XML prolog declarations natively.

### 1.2 Hardened `libxml2` Configuration (XXE & Billion-Laughs Defense)

- **Do NOT use naive substring checks** (`body.contains("<!ENTITY")`) — legitimate tech articles frequently contain `<!ENTITY` inside `<![CDATA[...]]>` code samples.
- Configure parser context (`xmlParserCtxtPtr`):
  - Options: `XML_PARSE_NONET | XML_PARSE_COMPACT | XML_PARSE_RECOVER | XML_PARSE_NOERROR | XML_PARSE_NOWARNING`
  - **NEVER** set `XML_PARSE_NOENT`, `XML_PARSE_DTDLOAD`, `XML_PARSE_DTDVALID`, or `XML_PARSE_HUGE`.
  - Install a process-wide custom external entity loader (`xmlSetExternalEntityLoader`) that ALWAYS returns `nullptr`.
  - Keep libxml2's default entity amplification factor limit active (libxml2 ≥ 2.13).
  - After parsing `xmlDocPtr`, inspect `doc->intSubset` and `doc->extSubset`: if any `XML_EXTERNAL_GENERAL_PARSED_ENTITY`, `XML_EXTERNAL_GENERAL_UNPARSED_ENTITY`, or `XML_EXTERNAL_PARAMETER_ENTITY` declaration exists in the DTD, reject the document as unsafe (`"External entity declaration rejected"`).

### 1.3 Format Field Mapping Matrix

| Canonical Field | RSS 2.0 / 0.9x | RSS 1.0 (RDF) | Atom 1.0 | JSON Feed 1.1 |
|---|---|---|---|---|
| `feed.title` | `channel/title` | `channel/title` | `feed/title` | `title` |
| `feed.siteUrl` | `channel/link` | `channel/link` | `feed/link[@rel='alternate' or not(@rel)]/@href` | `home_page_url` |
| `feed.description` | `channel/description` | `channel/description` | `feed/subtitle` | `description` |
| `feed.iconUrl` | `channel/image/url` | `image/url` | `feed/icon` or `feed/logo` | `icon` or `favicon` |
| `feed.ttlMinutes` | `channel/ttl` (int) | `sy:updatePeriod`+`sy:updateFrequency` | — | — |
| `item.guid` | `guid` (trimmed) | `@rdf:about` or `link` | `entry/id` | `id` |
| `item.url` | `link` (or `guid[@isPermaLink='true']`) | `link` | `link[@rel='alternate' or not(@rel)]/@href` | `url` or `external_url` |
| `item.title` | `title` | `title` | `title` (`type=html/xhtml` decoded) | `title` |
| `item.author` | `dc:creator` → `author` | `dc:creator` | `author/name` (fallback `feed/author/name`) | `authors[0].name` → `author.name` |
| `item.html` | `content:encoded` → `description` | `content:encoded` → `description` | `content` (`xhtml` serialized children, `html` text, `text` escaped `<p>`) → `summary` | `content_html` → escaped `content_text` |
| `item.summary` | `description` (plain text ≤ 400 chars) | `description` | `summary` | `summary` |
| `item.publishedAt` | `pubDate` → `dc:date` → `atom:updated` | `dc:date` | `published` → `updated` | `date_published` → `date_modified` |
| `item.enclosures` | `<enclosure>`, `<media:content>`, `<media:thumbnail>` | `<enc:enclosure>` | `<link rel="enclosure">` | `attachments[]` |

- **`xml:base` resolution:** Maintain an ancestor stack of `xml:base` attributes starting from `meta.finalUrl`. Resolve every relative `link`, `href`, and `enclosure/@url` against the innermost active base URL.
- **Ingest cap:** Sort items newest-first (preserving feed order for ties) and keep at most the **newest 300 items** per fetch (`architecture.md` §10.1).

### 1.4 Date Parsing & Deterministic Fallback GUID

- **Date formats supported:** RFC 3339 / ISO 8601 (with `Z`, `±HH:MM`, fractional seconds), RFC 822 / 1123 / 2822 (including common North American/UTC timezone abbreviations `EST`, `EDT`, `PST`, `PDT`, `CST`, `GMT`, `UTC`), and fallback `yyyy-MM-dd HH:mm:ss` / `yyyy-MM-dd`.
- **Missing / future-clamped dates:** If unparseable, `item.hasParsedDate = false` and `publishedAt` is assigned `fetchTime` at DB persist time (never NULL). Future dates > `now + 24h` are clamped to `fetchTime` so broken feeds cannot permanently pin articles at the top of "All Articles".
- **Deterministic Fallback GUID (NEVER uses `fetchTime`):**
  1. Non-empty `<guid>` / `<id>` (trimmed, max 512 chars; if > 512 chars, hash as `tide-g-<sha256>`).
  2. Else if `item.url` is valid http(s): `"tide-u-" + sha256(canonicalUrlKey(item.url)).left(32)`.
  3. Else: `"tide-f-" + sha256(item.title + "\n" + item.author + "\n" + (hasParsedDate ? QString::number(rawPublishedAt) : "")).left(32)`.

---

## 2. Single-Pass `HtmlSanitizer` (`src/core/html_sanitizer.*`)

Replaces the prototype's regex sanitizer and unsafe `QTextDocument::toPlainText()`. Implemented strictly on **`lexbor`** (`lxb_html_document_t`) in **one DOM parse pass**, returning sanitized HTML, plain text, excerpt, word count, and resolved image URLs simultaneously:

```cpp
struct SanitizeResult {
    QString sanitizedHtml;   // Canonical safe HTML stored in article.content_html
    QString plainText;       // Clean plain text stored in article.content_text (FTS5 + TTS)
    QString excerpt;         // <= 240 chars preview
    int wordCount = 0;
    QVector<QUrl> imageUrls; // Validated http(s) image URLs for optional prefetch
};

SanitizeResult HtmlSanitizer::sanitize(const QString& rawHtml, const QUrl& articleBaseUrl);
```

### 2.1 Security Policy (Allowlist Walker)

- **Hard-drop subtrees (tag + all descendants removed):** `script`, `style`, `iframe`, `frame`, `frameset`, `object`, `embed`, `applet`, `form`, `input`, `button`, `select`, `textarea`, `noscript`, `template`, `svg`, `math`, `meta`, `link`, `base`, `head`.
- **Allowed tags (all other tags unwrapped—children kept, tag stripped):**
  `p br a img figure figcaption strong em b i u s del ins mark blockquote pre code ul ol li dl dt dd h1 h2 h3 h4 h5 h6 table thead tbody tfoot tr td th hr span div sub sup video audio source picture`.
- **Allowed attributes per tag (all others, including `style`, `class`, `id`, `on*`, dropped):**
  - `a`: `href`, `title` (auto-inject `rel="noopener noreferrer"`)
  - `img`: `src`, `srcset`, `alt`, `title`, `width`, `height`
  - `source`: `src`, `srcset`, `type`, `media`
  - `video`, `audio`: `src`, `poster`, `title`
  - `td`, `th`: `colspan`, `rowspan`
  - `code`, `pre`: (no untrusted attributes)
- **URL validation (`href`, `src`, `poster`, each `srcset` URL candidate):**
  - Strip ASCII control chars / whitespace; resolve relative URLs against `articleBaseUrl`.
  - Allow ONLY `http`, `https` (plus `mailto` on `<a href>`).
  - Drop `javascript:`, `vbscript:`, `file:`, `data:` (prevents SVG/HTML data-URI attacks).
  - Re-escape all serialized text nodes (`& < >`) and attribute values (`& < > " '`).
- **Dimensions clamping:** Parse integer `width`/`height` on `<img>`; discard negative, zero, or `> 4096` values (prevents tracking-pixel distortion and huge layout boxes). Drop obvious 1×1 tracking pixels (`width == 1 && height == 1`).

### 2.2 Reader HTML Transform (`core::prepareHtmlForTextBrowser`)

Because `QTextBrowser` implements a subset of HTML4/CSS2.1 and ignores `<picture>`, `srcset`, `<video>`, and `<audio>`, `ReaderView` runs a pure DOM transform over `sanitizedHtml` (or `extractedHtml`) right before display:
1. **`<picture>` collapse:** Inspect child `<source srcset>` and fallback `<img src>`; pick the best validated URL matching `~800px`–`1200px` width (preferring JPEG/PNG/WebP over unsupported AVIF), emit a clean `<img src="...">` with `alt`.
2. **`<img srcset>` without `src`:** Promote best validated `srcset` URL into `src`.
3. **`<video>` & `<audio>` cards:** Replace with a styled clickable placeholder block (`<div class="media-card"><a href="…">▶ Play Video / Audio in Browser</a></div>`, displaying `poster` thumbnail if present).
4. **Enclosures:** Append podcast audio / video / PDF attachment cards from `ArticleDetail::enclosures` below the article body.
5. **Remote images disabled mode:** Strip `<img src>` and render `[Image: <alt> — Click to load]` links when `reading.load_remote_images == false`.

---

## 3. Async Post-Ingest `ContentExtractor` (`src/services/content_extractor.*`)

Runs **asynchronously after** feed ingestion commits (never blocking `IngestPipeline`):

### 3.1 Trigger Rules
- **Auto-trigger (configurable, on by default):** Enqueued after ingest when `article.wordCount < 120` (or `content_html` ends with truncation markers like `[...]`, `Read more`, `Continue reading`) AND `article.url` is valid `http(s)` AND `extract_status == NotAttempted`.
- **Manual trigger:** User clicks "Load Full Article" (`e` shortcut) in `ReaderView` → runs on `Interactive` lane.

### 3.2 Worker & Readability Algorithm (`src/core/readability_extractor.*`)
- **Concurrency:** Bounded background queue (max 2 concurrent fetches, shares `Background` per-host rate limiter, max body 5 MB, timeout 15 s).
- **Algorithm (pure C++ on `lexbor` DOM on `QThreadPool`):**
  1. Remove boilerplate elements (`nav`, `header`, `footer`, `aside`, `script`, `style`, `form`, comments, elements with hidden CSS or ad/share/comment/sidebar class/id regexes).
  2. Score candidate block containers (`article`, `main`, `section`, `div`):
     - Base tag score (`<article>`: +15, `<main>`: +15, `<div>`: +5).
     - Add per `<p>` descendant with ≥ 25 chars: `1 + commaCount + min(textLen / 100, 3)`.
     - Penalize by link density: `finalScore = rawScore * (1.0 - linkTextLen / totalTextLen)`.
  3. Select highest-scoring container; preserve `<pre>/<code>`, `<blockquote>`, `<figure>/<img>`, tables, headings.
  4. Pass extracted HTML through `HtmlSanitizer::sanitize(extracted, articleUrl)` (guaranteeing identical security guarantees!).
  5. **Quality guard:** Accept only if extracted `wordCount >= max(60, originalWordCount * 1.3)`.
  6. **Persistence (never overwrites original `content_html`):**
     - Save to `article.extracted_html`, set `extract_status = Succeeded`, `extracted_at = now`.
     - If original `content_text` was empty or `< 120` words, update `article.content_text` and `word_count` so FTS5 search and TTS cover the full extracted text!
     - On failure/low quality, set `extract_status = Failed` (or `Skipped`) so it is not retried automatically; UI falls back gracefully to original feed HTML + "Open Original" link.

---

## 4. `OpmlService` (`src/services/opml_service.*`)

- **Import (`QXmlStreamReader`, `setEntityExpansionLimit(0)`):**
  - Supports **arbitrary nested `<outline>` folders** (recursively creating `folder` rows with `parent_id`, respecting unique case-insensitive names per parent).
  - Any `<outline>` with `xmlUrl` is a feed: validate `http(s)`, compute `url_key`, collapse duplicates (existing subscription skipped and reported; if existing feed has no folder and OPML specifies one, optionally assign folder).
  - Stagger `next_fetch_at` in batches of 20 feeds / 15 seconds (see [03-network-and-scheduler-spec.md](03-network-and-scheduler-spec.md)).
  - Return structured `ImportReport`: `{importedCount, skippedDuplicateCount, failedItems[{title, url, reason}]}` with a "Retry Failed" action.
- **Export (`QXmlStreamWriter`, UTF-8):**
  - Recursively writes the full nested folder tree (`<outline text="..." title="...">`) and all feeds (`type="rss"`, `text`, `title`, `xmlUrl`, `htmlUrl`), plus uncategorized root feeds.
  - Atomic write via `QSaveFile` (no partial/corrupted OPML on crash).

---

## 5. Acceptance Criteria

- [ ] `FeedParser` passes corpus tests for RSS 0.91/1.0/2.0, Atom 1.0 (text/html/xhtml + `xml:base`), JSON Feed 1.1, ISO-8859-1 feeds, and CDATA containing `<!ENTITY` (no false positive rejection).
- [ ] XXE and billion-laughs payloads are rejected safely in < 50 ms with bounded memory.
- [ ] `HtmlSanitizer` strips all XSS vectors (`<script>`, `on*`, `javascript:`, `data:text/html`, nested `<svg>`), runs completely off the GUI thread, and produces identical results under fuzzing with zero crashes.
- [ ] `prepareHtmlForTextBrowser()` converts `<picture>`/`srcset`/`<video>`/`<audio>` into visible elements in `QTextBrowser`.
- [ ] `OpmlService` round-trips a 3-level nested Feeder OPML file with zero data loss and deduplicates identical canonical URLs.
