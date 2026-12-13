// Domain and cross-phase value types for every layer above tide_core (02 §1, 04 §1).
//
// Every timestamp in this header is a qint64 UTC Unix epoch second, 0 = unset (02 §1).
// QDateTime is a parsing and formatting boundary concern and must not appear in a type that
// tide_core and the headless tests compile: those targets link Qt6::Core only.
//
// The types are the contract between the storage, network and service layers, so later
// phases add behaviour around them rather than fields to them. A missing member is a design
// change, not a local edit.
#pragma once

#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QVector>

#include <optional>

namespace tide {

// 02 §1 — where a feed's items come from (07 §3). The enum value is persisted in
// `feed.source_kind` as an int, so the numbers are part of the on-disk contract.
enum class SourceKind : int {
    Rss = 0, YouTube, Mastodon, Bluesky, Telegram, GoogleNews, HtmlScrape, Imap
};

// 02 §1 — state of the post-ingest full-text extraction (04 §3.2).
enum class ExtractStatus : int {
    NotAttempted = 0, Succeeded = 1, Failed = 2, Skipped = 3
};

struct Folder {
    qint64 id = 0;
    std::optional<qint64> parentId;
    QString name;
    int position = 0;
    qint64 createdAt = 0;
};

struct Tag {
    qint64 id = 0;
    QString name;
    QString color;  // Hex "#rrggbb" or empty.
};

struct Feed {
    qint64 id = 0;
    QString url;
    QString urlKey;  // core::canonicalUrlKey(url) — 02 §2.1.
    QString siteUrl;
    QString title;
    QString customTitle;  // Empty => displayTitle() falls back to title, then url.
    QString description;
    QString iconUrl;
    QByteArray iconBlob;
    QString iconEtag;
    qint64 iconFetchedAt = 0;
    std::optional<qint64> folderId;
    int position = 0;  // Sibling order inside folderId (D-009.4).
    SourceKind sourceKind = SourceKind::Rss;
    QString sourceConfigJson;
    std::optional<int> ttlMinutes;
    std::optional<int> pollIntervalMinutes;  // 1..1440; nullopt => global default.
    QString etag;
    QString lastModified;
    qint64 lastFetchAt = 0;
    qint64 lastSuccessAt = 0;
    qint64 nextFetchAt = 0;
    int errorCount = 0;
    QString lastError;
    bool disabled = false;
    bool notifyNew = true;
    std::optional<int> retentionOverride;  // nullopt => global; 0 => unlimited.
    qint64 createdAt = 0;
    qint64 updatedAt = 0;

    // 02 §1 — sidebar and list label. Renaming a feed never touches `title`, so the user's
    // name survives feed refreshes that rewrite the parsed title.
    QString displayTitle() const {
        if (!customTitle.isEmpty()) return customTitle;
        return title.isEmpty() ? url : title;
    }
};

// 02 §1 — the only article shape an article list may load. Keep this the lightweight
// projection: body fields live in ArticleDetail so a 200-row page stays inside the ≤ 50 ms /
// ≤ 500 MB budgets (02 §1.1).
struct ArticleListItem {
    qint64 id = 0;
    qint64 feedId = 0;
    QString feedTitle;
    QString title;
    QString excerpt;  // <= 240 chars derived from summary/content_text.
    QString author;
    QString hash;  // core::articleDuplicateHash — duplicate grouping only.
    qint64 publishedAt = 0;
    bool isRead = false;
    bool isStarred = false;
    bool hasNote = false;
    bool hasEnclosure = false;
    bool hasTags = false;  // At least one tag; list rows never load tag names.
    int duplicateCount = 0;  // Populated when duplicate collapse is active.
    QString searchSnippet;   // Populated only for FTS5 search queries.
    double searchRank = 0.0;
};

struct Enclosure {
    qint64 id = 0;
    qint64 articleId = 0;
    QString url;
    QString mime;
    qint64 byteLength = -1;  // -1 = unknown (no Content-Length at parse time).
    QString title;
};

struct ArticleAiResult {
    qint64 id = 0;
    qint64 articleId = 0;
    QString kind;        // "summary" | "translation".
    QString targetLang;  // "" for summary, ISO-639-1 for translation.
    QString model;
    QString content;
    qint64 createdAt = 0;
};

// 02 §1 — full article, loaded on selection in ReaderView.
struct ArticleDetail {
    qint64 id = 0;
    qint64 feedId = 0;
    QString guid;
    QString url;
    QString title;
    QString author;
    qint64 publishedAt = 0;
    qint64 fetchedAt = 0;
    QString summary;
    QString contentHtml;
    QString extractedHtml;
    ExtractStatus extractStatus = ExtractStatus::NotAttempted;
    qint64 extractedAt = 0;
    QString contentText;
    QString lang;
    int wordCount = 0;
    QString hash;
    bool isRead = false;
    bool isStarred = false;
    bool isHidden = false;
    qint64 readAt = 0;
    qint64 notifiedAt = 0;
    QString note;
    QVector<Enclosure> enclosures;
    QVector<Tag> tags;
    QVector<ArticleAiResult> aiResults;
};

// 04 §1.3/§1.4 — one attachment as the parser saw it, before it becomes Enclosure rows.
struct ParsedEnclosure {
    QUrl url;
    QString mime;
    qint64 byteLength = -1;
    QString title;
};

// 04 §1.3/§1.4 — one item as the parser produced it. Dates stay qint64 epoch seconds; the
// parser owns QDateTime and clamps at its own boundary (04 §1.4).
struct ParsedItem {
    QString guid;  // Trimmed <guid>/<id>, empty when absent (feeds the fallback chain).
    QUrl url;
    QString title;
    QString author;
    QString html;     // content:encoded / Atom content / JSON content_html, unsanitized.
    QString summary;  // Plain text, <= 400 chars (04 §1.3).
    qint64 publishedAt = 0;     // 0 when unparseable; caller substitutes fetch time.
    qint64 rawPublishedAt = 0;  // Parsed value before clamping; fallback-GUID input (04 §1.4).
    bool hasParsedDate = false;
    QVector<ParsedEnclosure> enclosures;
};

// 04 §1.3 — channel-level metadata plus the item batch that survived the 300-item cap.
struct ParsedFeed {
    QString title;
    QUrl siteUrl;
    QString description;
    QUrl iconUrl;
    std::optional<int> ttlMinutes;
    QVector<ParsedItem> items;
};

// 04 §1.1 — transport facts the parser needs to resolve relative URLs and to stamp dates.
// finalUrl is the root xml:base after redirects; fetchedAt is epoch seconds.
struct HttpMeta {
    QUrl finalUrl;
    QString contentType;
    qint64 fetchedAt = 0;
};

// 04 §1.1 — the whole parse attempt. `format` is "rss2" | "rss1" | "atom1" | "json1".
struct ParseResult {
    bool ok = false;
    QString format;
    ParsedFeed feed;
    QString error;
};

// 02 §5.4 — what one feed fetch changed, emitted after COMMIT so the models can patch rows
// without requerying.
struct IngestDelta {
    QVector<qint64> insertedIds;
    QVector<qint64> updatedIds;
};

// 03 §1.2 — call-site intent of a network request; the URL/redirect policy is derived from
// it rather than from bare booleans. Declared in core because the scheduler (services) and
// the fetcher (net) both name it, and 01 §2 forbids either layer depending on the other.
enum class FetchKind {
    Feed,        // Scheduler poll or manual feed refresh.
    Discovery,   // Add Feed landing page and FeedFinder probes.
    Image,       // Reader image.
    Favicon,     // Feed icon.
    Extraction,  // Full-text article extraction.
    Outbox,      // Slack / Discord / Teams / custom webhook delivery.
    Ai,          // BYO-key summary or translation call.
    Sync         // FreshRSS Google Reader API.
};

// 02 §5.3 — parsed search input for Scope::Search. The field holds the FTS5 MATCH expression
// produced by SearchQueryParser; the parser and its filter predicates are a phase-3 detail.
struct Scope {
    enum class Kind : int {
        All = 0, Unread, Starred, Today, Feed, Folder, Tag, Search, Digest
    };

    Kind kind = Kind::All;
    qint64 id = 0;                // Feed / Folder / Tag row id; unused otherwise.
    bool recursive = false;       // Folder only: include descendant folders (02 §5.1).
    QString searchQuery;          // Search only: FTS5 MATCH expression.

    static Scope all() { return Scope{}; }
    static Scope unread() { return Scope{Kind::Unread, 0, false, {}}; }
    static Scope starred() { return Scope{Kind::Starred, 0, false, {}}; }
    static Scope today() { return Scope{Kind::Today, 0, false, {}}; }
    static Scope digest() { return Scope{Kind::Digest, 0, false, {}}; }

    static Scope feed(qint64 feedId) { return Scope{Kind::Feed, feedId, false, {}}; }

    static Scope folder(qint64 folderId, bool includeSubfolders) {
        return Scope{Kind::Folder, folderId, includeSubfolders, {}};
    }

    static Scope tag(qint64 tagId) { return Scope{Kind::Tag, tagId, false, {}}; }

    static Scope search(const QString& matchExpression) {
        return Scope{Kind::Search, 0, false, matchExpression};
    }
};

// 02 §5.1 — date sort is the default page order.
enum class SortOrder : int {
    PublishedDesc = 0,  // ORDER BY published_at DESC, id DESC.
    RelevanceAsc        // FTS5 bm25 rank ASC, id DESC; search results only.
};

// 02 §5.1 — the last row of the previous page, in whichever order produced it. `byRank`
// selects the {rank, id} variant; otherwise the {publishedAt, id} variant is used.
struct KeysetCursor {
    bool byRank = false;
    qint64 id = 0;
    qint64 publishedAt = 0;
    double rank = 0.0;

    static KeysetCursor forDate(qint64 publishedAtEpoch, qint64 articleId) {
        return KeysetCursor{false, articleId, publishedAtEpoch, 0.0};
    }

    static KeysetCursor forRank(double bm25Rank, qint64 articleId) {
        return KeysetCursor{true, articleId, 0, bm25Rank};
    }
};

// 02 §5.1 — one page request. The duplicate-collapse policy belongs to the model and the
// setting (reading.collapse_duplicates), so the type only carries the resolved flag.
struct ArticleQuery {
    Scope scope;
    SortOrder sort = SortOrder::PublishedDesc;
    std::optional<KeysetCursor> cursor;
    bool collapseDuplicates = false;
    int limit = 200;
};

namespace core {

// 02 §5.1 — the recursive folder CTE stops at this depth, which is also the limit folder
// reparenting enforces (05 §2).
inline constexpr int kMaxFolderDepth = 32;

}  // namespace core

}  // namespace tide
