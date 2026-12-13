// The `article` table: pages, search, detail, mark-read/undo and the ingest primitives.
//
// Everything a list renders comes from ArticleRepository::page, whose SQL is built by
// query_builder so the EXPLAIN golden test pins the statement production runs. Every value is a
// bind; the only interpolated text is a closed-enum fragment.
#pragma once

#include <QHash>
#include <QString>
#include <QVector>

#include <optional>

#include "core/types.h"
#include "storage/database.h"
#include "storage/repositories/prepared_query.h"
#include "storage/repositories/query_builder.h"

namespace tide::storage {

// 02 §5.4 — one parsed item as the article row stores it. Phase 2 maps ParsedItem onto this:
// `contentHtml` is the sanitized body and `contentText` the plain text the FTS trigger indexes.
struct IngestArticle {
    QString guid;
    QString url;
    QString title;
    QString author;
    QString summary;
    QString contentHtml;
    QString contentText;
    QString hash;
    qint64 publishedAt = 0;
    QVector<tide::ParsedEnclosure> enclosures;
};

// 02 §5.4 step 3 — what one upsert did. `id` is the article's rowid in every case.
struct UpsertOutcome {
    enum class Kind : int { Inserted = 0, Updated, Unchanged };

    Kind kind = Kind::Unchanged;
    qint64 id = 0;
};

// 02 §5.5 — what one undo did. `chunkSizes` is the evidence that the undo ran in blocks of at
// most kUndoChunkSize ids rather than one unbounded IN list.
struct UndoReport {
    int restored = 0;
    QVector<int> chunkSizes;
};

// 02 §6.1 / D-014 — one feed's retention picture. `protectedRows` are the rows retention may
// never delete (starred, or unread and fetched inside the protection window); the per-feed
// limit counts `totalRows`, protected rows included.
struct RetentionFeedCounts {
    qint64 feedId = 0;
    int totalRows = 0;
    int protectedRows = 0;
};

class ArticleRepository {
public:
    explicit ArticleRepository(Database& db);

    // 02 §5.1/§5.3 — appends one page to `out`. Search scope goes through the FTS branch of the
    // builder; every other scope is a date-ordered keyset page.
    std::optional<StorageError> page(const tide::ArticleQuery& query, const PageFilter& filter,
                                     QVector<tide::ArticleListItem>* out);

    // 02 §5.2 — unread count per feed. Feeds with no unread row are absent from the hash.
    std::optional<StorageError> unreadCounts(QHash<qint64, int>* out);

    // 02 §1 — the full row plus enclosures, tags and AI results. Never part of a list query.
    std::optional<StorageError> detail(qint64 articleId, tide::ArticleDetail* out, bool* found);

    // 02 §5.5 — one UPDATE ... RETURNING id statement over the view, so the ids it returns are
    // exactly the rows whose is_read changed, and nothing else can interleave inside it.
    std::optional<StorageError> markRead(const tide::Scope& scope, const PageFilter& filter,
                                         qint64 readAt, QVector<qint64>* ids);

    // 02 §5.5 — restores exactly `ids` inside one transaction, in blocks of kUndoChunkSize.
    std::optional<StorageError> undoMarkRead(const QVector<qint64>& ids, UndoReport* report);

    // Single-row writes. setNote/setRead go through the FTS trigger, which re-indexes only when
    // a column it indexes actually changed (docs/schema.sql).
    std::optional<StorageError> setRead(qint64 articleId, bool isRead, qint64 readAt);
    std::optional<StorageError> setStarred(qint64 articleId, bool starred);
    std::optional<StorageError> setNote(qint64 articleId, const QString& note);

    // Cascades to enclosure/article_tag/article_ai and fires the FTS delete trigger.
    std::optional<StorageError> remove(qint64 articleId);

    // 02 §1 / D-009 — a rule-hidden article leaves every view; phase 3's RuleEngine is the
    // caller. is_hidden is part of every page index predicate, so hiding is also what makes the
    // "hidden rows never appear in a page" assertion testable.
    std::optional<StorageError> setHidden(qint64 articleId, bool hidden);

    // 02 §5.4 step 1 — one indexed lookup for the batch's guids, so classification cannot depend
    // on fetched_at (two ingests inside the same second are otherwise indistinguishable).
    std::optional<StorageError> existingIds(qint64 feedId, const QVector<QString>& guids,
                                            QHash<QString, qint64>* out);

    // 02 §5.4 step 2 — INSERT ... ON CONFLICT(feed_id, guid) DO UPDATE ... WHERE <column diff>.
    // `knownId` is the pre-queried rowid for this guid, 0 when the guid is new.
    std::optional<StorageError> upsert(qint64 feedId, const IngestArticle& article,
                                       qint64 fetchedAt, qint64 knownId, UpsertOutcome* outcome);

    // 02 §5.4 step 3 / D-009.1 — delete the urls not in the new set, insert the rest with OR
    // IGNORE, so re-ingesting the same item can never duplicate an enclosure.
    std::optional<StorageError> replaceEnclosures(
            qint64 articleId, const QVector<tide::ParsedEnclosure>& enclosures);

    // 08 §4 test 3 — how many `enclosure` rows still reference this article id, including after
    // the article itself is gone. detail() returns before reading the child tables once the
    // article row is missing, so this count is the only repository-level view of the cascade.
    std::optional<StorageError> enclosureCount(qint64 articleId, int* count);

    // 02 §6.1 / D-014 — per-feed totals and protection counts in one grouped scan.
    std::optional<StorageError> retentionFeedCounts(qint64 protectCutoff,
                                                    QVector<RetentionFeedCounts>* out);

    // 02 §6.1 — the oldest `limit` deletable rows of one feed, ordered as
    // idx_article_retention_feed orders them (published_at ASC, id ASC).
    std::optional<StorageError> retentionCandidates(qint64 feedId, qint64 protectCutoff, int limit,
                                                    QVector<qint64>* ids);

    // 02 §6.1 — the same selection across every feed, for `retention.global_max`.
    std::optional<StorageError> globalRetentionCandidates(qint64 protectCutoff, int limit,
                                                          QVector<qint64>* ids);

    // 02 §6.1 — deletes `ids` only while they still satisfy the two protection rules, and
    // returns what the DELETE actually removed. Repeating the predicates here is what makes a
    // star applied between selection and deletion safe.
    std::optional<StorageError> retentionDelete(const QVector<qint64>& ids, qint64 protectCutoff,
                                                QVector<qint64>* removed);

    // The exact SQL + binds of a named query, for the EXPLAIN golden test (T1.5 correction 1).
    // Delegates to the builder page()/markRead()/unreadCounts() execute, so a pinned plan cannot
    // drift from the statement production runs.
    static std::optional<StorageError> verifiedQuery(VerifiedQuery query, PreparedQuery* out);

private:
    Database& db_;
};

}  // namespace tide::storage
