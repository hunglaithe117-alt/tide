// The `article` table: pages, search, detail, mark-read/undo and the ingest primitives.
//
// Everything a list renders comes from ArticleRepository::page, whose SQL is built by
// query_builder so the EXPLAIN golden test pins the statement production runs. Every value is
// a bind; the only interpolated text is a closed-enum fragment.
#pragma once

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

#include "core/types.h"
#include "storage/database.h"
#include "storage/repositories/prepared_query.h"
#include "storage/repositories/query_builder.h"

namespace tide::storage {

// An article shorter than this is treated as a teaser: full-text extraction is worth trying, and
// extracted text replaces the feed's own in search and speech.
inline constexpr int kThinArticleWords = 120;

// What the user's rules do to one article's row. Additive: nothing is ever unread, unstarred or
// untagged.
struct RuleActions {
    bool markRead = false;
    bool star = false;
    bool hide = false;
    QStringList tags;  // Names. Missing tags are created.

    bool isEmpty() const { return !markRead && !star && !hide && tags.isEmpty(); }
};

// One parsed item as the article row stores it: `contentHtml` is the sanitized body and
// `contentText` the plain text the FTS trigger indexes.
struct IngestArticle {
    QString guid;
    QString url;
    QString title;
    QString author;
    QString summary;
    QString contentHtml;
    QString contentText;
    QString hash;
    qint64 publishedAt = 0;  // 0: no date. Placed at the first fetch, and never moved after that.
    int wordCount = 0;
    QVector<tide::ParsedEnclosure> enclosures;
    RuleActions actions;  // Applied only when the article is new.
};

// What one upsert did. `id` is the article's rowid in every case.
struct UpsertOutcome {
    enum class Kind : int { Inserted = 0, Updated, Unchanged };

    Kind kind = Kind::Unchanged;
    qint64 id = 0;
};

// What full-text extraction needs to know about a stored article.
struct ExtractionCandidate {
    qint64 id = 0;
    qint64 feedId = 0;
    QString url;
    int wordCount = 0;
    QString textTail;  // The end of content_text, where truncation markers are.
    tide::ExtractStatus status = tide::ExtractStatus::NotAttempted;
};

// `html` (sanitized), `text` and `wordCount` are used only when `status` is Succeeded.
struct ExtractionResult {
    tide::ExtractStatus status = tide::ExtractStatus::Failed;
    QString html;
    QString text;
    int wordCount = 0;
    qint64 extractedAt = 0;
};

// What one undo did. `chunkSizes` is the evidence that the undo ran in blocks of at most
// kUndoChunkSize ids rather than one unbounded IN list.
struct UndoReport {
    int restored = 0;
    QVector<int> chunkSizes;
};

// One feed's retention picture. `protectedRows` are the rows retention may never delete
// (starred, or unread and fetched inside the protection window); the per-feed limit counts
// `totalRows`, protected rows included.
struct RetentionFeedCounts {
    qint64 feedId = 0;
    int totalRows = 0;
    int protectedRows = 0;
};

class ArticleRepository {
public:
    explicit ArticleRepository(Database& db);

    // Appends one page to `out`. Search scope goes through the FTS branch of the builder; every
    // other scope is a date-ordered keyset page.
    std::optional<StorageError> page(const tide::ArticleQuery& query, const PageFilter& filter,
                                     QVector<tide::ArticleListItem>* out);

    // The same page with `query.collapseDuplicates`: copies of a story published within
    // `duplicateWindowHours` are folded into the oldest one, which gets a duplicateCount. Grouping
    // looks at every row of the view, not just this page, so paging stays stable, and only at rows
    // of the view, so an unread copy of a read article still shows up in Unread. A page shorter
    // than the limit is the last one. The flag has no effect on relevance-ordered search.
    std::optional<StorageError> page(const tide::ArticleQuery& query, const PageFilter& filter,
                                     int duplicateWindowHours,
                                     QVector<tide::ArticleListItem>* out);

    // How many rows the view holds in total.
    std::optional<StorageError> count(const tide::Scope& scope, const PageFilter& filter,
                                      int* out);

    // Unread count per feed. Feeds with no unread row are absent from the hash.
    std::optional<StorageError> unreadCounts(QHash<qint64, int>* out);

    // The full row plus enclosures, tags and AI results. Never part of a list query.
    std::optional<StorageError> detail(qint64 articleId, tide::ArticleDetail* out, bool* found);

    // One UPDATE ... RETURNING id statement over the view, so the ids it returns are exactly
    // the rows whose is_read changed, and nothing else can interleave inside it.
    std::optional<StorageError> markRead(const tide::Scope& scope, const PageFilter& filter,
                                         qint64 readAt, QVector<qint64>* ids);

    // Restores exactly `ids` inside one transaction, in blocks of kUndoChunkSize.
    std::optional<StorageError> undoMarkRead(const QVector<qint64>& ids, UndoReport* report);

    // Single-row writes. setNote/setRead go through the FTS trigger, which re-indexes only when
    // a column it indexes actually changed.
    std::optional<StorageError> setRead(qint64 articleId, bool isRead, qint64 readAt);
    std::optional<StorageError> setStarred(qint64 articleId, bool starred);
    std::optional<StorageError> setNote(qint64 articleId, const QString& note);

    // Cascades to enclosure/article_tag/article_ai and fires the FTS delete trigger.
    std::optional<StorageError> remove(qint64 articleId);

    // A rule-hidden article leaves every view. is_hidden is part of every page index predicate,
    // so hiding is also what makes the "hidden rows never appear in a page" assertion testable.
    std::optional<StorageError> setHidden(qint64 articleId, bool hidden);

    // One indexed lookup for the batch's guids, so classification cannot depend on fetched_at
    // (two ingests inside the same second are otherwise indistinguishable).
    std::optional<StorageError> existingIds(qint64 feedId, const QVector<QString>& guids,
                                            QHash<QString, qint64>* out);

    // INSERT ... ON CONFLICT(feed_id, guid) DO UPDATE ... WHERE <column diff>. `knownId` is the
    // pre-queried rowid for this guid, 0 when the guid is new.
    std::optional<StorageError> upsert(qint64 feedId, const IngestArticle& article,
                                       qint64 fetchedAt, qint64 knownId, UpsertOutcome* outcome);

    // Deletes the urls not in the new set and upserts the rest. A detail the feed stops sending
    // (or sends in only one of two entries for the same url) keeps its last known value.
    std::optional<StorageError> replaceEnclosures(
            qint64 articleId, const QVector<tide::ParsedEnclosure>& enclosures);

    // How many `enclosure` rows still reference this article id, including after the article
    // itself is gone. detail() returns before reading the child tables once the article row is
    // missing, so this count is the only repository-level view of the cascade.
    std::optional<StorageError> enclosureCount(qint64 articleId, int* count);

    // Visible articles among `ids`, in id order.
    std::optional<StorageError> extractionCandidates(const QVector<qint64>& ids,
                                                     QVector<ExtractionCandidate>* out);

    // Records an extraction attempt. Never touches content_html, and a failure never replaces an
    // earlier success. The searchable text is replaced only for articles under kThinArticleWords.
    std::optional<StorageError> saveExtraction(qint64 articleId, const ExtractionResult& result);

    // Per-feed totals and protection counts in one grouped scan.
    std::optional<StorageError> retentionFeedCounts(qint64 protectCutoff,
                                                    QVector<RetentionFeedCounts>* out);

    // The oldest `limit` deletable rows of one feed, ordered as idx_article_retention_feed
    // orders them (published_at ASC, id ASC).
    std::optional<StorageError> retentionCandidates(qint64 feedId, qint64 protectCutoff, int limit,
                                                    QVector<qint64>* ids);

    // The same selection across every feed, for `retention.global_max`.
    std::optional<StorageError> globalRetentionCandidates(qint64 protectCutoff, int limit,
                                                          QVector<qint64>* ids);

    // Deletes `ids` only while they still satisfy the two protection rules, and returns what
    // the DELETE actually removed. Repeating the predicates here is what makes a star applied
    // between selection and deletion safe.
    std::optional<StorageError> retentionDelete(const QVector<qint64>& ids, qint64 protectCutoff,
                                                QVector<qint64>* removed);

    // The exact SQL + binds of a named query, for the EXPLAIN golden test. Delegates to the
    // builder page()/markRead()/unreadCounts() execute, so a pinned plan cannot drift from the
    // statement production runs.
    static std::optional<StorageError> verifiedQuery(VerifiedQuery query, PreparedQuery* out);

private:
    Database& db_;
};

}  // namespace tide::storage
