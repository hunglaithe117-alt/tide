#include "storage/repositories/article_repository.h"

#include <QStringList>

#include <algorithm>
#include <array>

#include "storage/repositories/statement.h"
#include "storage/repositories/transaction.h"

namespace tide::storage {
namespace {

using tide::ArticleDetail;
using tide::ArticleListItem;
using tide::ExtractStatus;

ArticleListItem readListItem(const Statement& statement, bool withSearchColumns) {
    ArticleListItem item;
    item.id = statement.integer64(ListId);
    item.feedId = statement.integer64(ListFeedId);
    item.feedTitle = statement.text(ListFeedTitle);
    item.title = statement.text(ListTitle);
    item.excerpt = statement.text(ListExcerpt);
    item.author = statement.text(ListAuthor);
    item.hash = statement.text(ListHash);
    item.publishedAt = statement.integer64(ListPublishedAt);
    item.isRead = statement.boolean(ListIsRead);
    item.isStarred = statement.boolean(ListIsStarred);
    item.hasNote = statement.boolean(ListHasNote);
    item.hasEnclosure = statement.boolean(ListHasEnclosure);
    item.hasTags = statement.boolean(ListHasTags);
    if (withSearchColumns) {
        item.searchSnippet = statement.text(ListSnippet);
        item.searchRank = statement.real(ListRank);
    }
    return item;
}

// Every IN list this repository builds is bounded by the undo block size (02 §5.5): it is a
// batch size that has already been argued for, and it keeps a 300-item ingest well under any
// SQLite build's variable limit.
constexpr qsizetype kInListChunk = kUndoChunkSize;

const QString kDetailColumns =
        QStringLiteral("id, feed_id, guid, url, title, author, published_at, fetched_at, "
                       "summary, content_html, extracted_html, extract_status, extracted_at, "
                       "content_text, lang, word_count, hash, is_read, is_starred, is_hidden, "
                       "read_at, notified_at, note");

std::optional<StorageError> bindNullIfEmpty(Statement& statement, int index,
                                            const QString& value) {
    if (value.isEmpty()) {
        return statement.bindNull(index);
    }
    return statement.bind(index, value);
}

std::optional<StorageError> bindNullIfNegative(Statement& statement, int index, qint64 value) {
    if (value < 0) {
        return statement.bindNull(index);
    }
    return statement.bind(index, value);
}

ExtractStatus extractStatusFromInt(int value) {
    switch (value) {
        case 1:
            return ExtractStatus::Succeeded;
        case 2:
            return ExtractStatus::Failed;
        case 3:
            return ExtractStatus::Skipped;
        default:
            return ExtractStatus::NotAttempted;
    }
}

// 02 §6.1 — the two hard protection rules, spelled once and ANDed into every retention
// statement: never delete `is_starred = 1`, never delete `is_read = 0 AND fetched_at > cutoff`.
// The cutoff bind belongs to the caller, so its placeholder index is a parameter.
QString retentionEligiblePredicate(int cutoffBind) {
    return QStringLiteral("is_starred = 0 AND (is_read = 1 OR fetched_at <= ?%1)")
            .arg(cutoffBind);
}

// Collects the first column of a prepared statement into `ids`.
std::optional<StorageError> collectIds(Statement& statement, QVector<qint64>* ids) {
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) {
            return failure;
        }
        if (!row) {
            return std::nullopt;
        }
        ids->append(statement.integer64(0));
    }
}

// The enclosure set of one article is small (an item rarely carries more than a handful), so the
// whole set is bound into one statement; the dedupe is by url because UNIQUE(article_id, url) is
// what "the same enclosure" means.
QVector<QString> enclosureUrls(const QVector<tide::ParsedEnclosure>& enclosures) {
    QVector<QString> urls;
    urls.reserve(enclosures.size());
    for (const tide::ParsedEnclosure& enclosure : enclosures) {
        const QString url = enclosure.url.toString(QUrl::FullyEncoded);
        if (!url.isEmpty() && !urls.contains(url)) {
            urls.append(url);
        }
    }
    return urls;
}

}  // namespace

ArticleRepository::ArticleRepository(Database& db) : db_(db) {}

std::optional<StorageError> ArticleRepository::verifiedQuery(VerifiedQuery query,
                                                             PreparedQuery* out) {
    return buildVerifiedQuery(query, out);
}

std::optional<StorageError> ArticleRepository::page(const tide::ArticleQuery& query,
                                                    const PageFilter& filter,
                                                    QVector<ArticleListItem>* out) {
    PreparedQuery prepared;
    if (auto failure = buildPageQuery(query, filter, &prepared)) {
        return failure;
    }
    Statement statement(db_, prepared, "article page");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bindAll(prepared.binds)) {
        return failure;
    }
    const bool search = query.scope.kind == tide::Scope::Kind::Search;
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) {
            return failure;
        }
        if (!row) {
            break;
        }
        out->append(readListItem(statement, search));
    }
    return std::nullopt;
}

std::optional<StorageError> ArticleRepository::unreadCounts(QHash<qint64, int>* out) {
    const PreparedQuery prepared = buildUnreadCountsQuery();
    Statement statement(db_, prepared, "unread counts");
    if (auto failure = statement.failure()) {
        return failure;
    }
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) {
            return failure;
        }
        if (!row) {
            break;
        }
        out->insert(statement.integer64(0), statement.integer(1));
    }
    return std::nullopt;
}

std::optional<StorageError> ArticleRepository::detail(qint64 articleId, ArticleDetail* out,
                                                      bool* found) {
    {
        Statement statement(db_,
                            QByteArray("SELECT ") + kDetailColumns.toUtf8()
                                    + " FROM article WHERE id = ?1",
                            "article detail");
        if (auto failure = statement.failure()) {
            return failure;
        }
        if (auto failure = statement.bind(1, articleId)) {
            return failure;
        }
        bool row = false;
        if (auto failure = statement.step(&row)) {
            return failure;
        }
        *found = row;
        if (!row) {
            return std::nullopt;
        }
        out->id = statement.integer64(0);
        out->feedId = statement.integer64(1);
        out->guid = statement.text(2);
        out->url = statement.text(3);
        out->title = statement.text(4);
        out->author = statement.text(5);
        out->publishedAt = statement.integer64(6);
        out->fetchedAt = statement.integer64(7);
        out->summary = statement.text(8);
        out->contentHtml = statement.text(9);
        out->extractedHtml = statement.text(10);
        out->extractStatus = extractStatusFromInt(statement.integer(11));
        out->extractedAt = statement.integer64(12);
        out->contentText = statement.text(13);
        out->lang = statement.text(14);
        out->wordCount = statement.integer(15);
        out->hash = statement.text(16);
        out->isRead = statement.boolean(17);
        out->isStarred = statement.boolean(18);
        out->isHidden = statement.boolean(19);
        out->readAt = statement.integer64(20);
        out->notifiedAt = statement.integer64(21);
        out->note = statement.text(22);
    }

    {
        Statement statement(db_,
                            "SELECT id, url, mime, byte_length, title FROM enclosure "
                            "WHERE article_id = ?1 ORDER BY id",
                            "article enclosures");
        if (auto failure = statement.failure()) {
            return failure;
        }
        if (auto failure = statement.bind(1, articleId)) {
            return failure;
        }
        while (true) {
            bool row = false;
            if (auto failure = statement.step(&row)) {
                return failure;
            }
            if (!row) {
                break;
            }
            tide::Enclosure enclosure;
            enclosure.id = statement.integer64(0);
            enclosure.articleId = articleId;
            enclosure.url = statement.text(1);
            enclosure.mime = statement.text(2);
            enclosure.byteLength = statement.isNull(3) ? -1 : statement.integer64(3);
            enclosure.title = statement.text(4);
            out->enclosures.append(enclosure);
        }
    }

    {
        Statement statement(db_,
                            "SELECT t.id, t.name, t.color FROM article_tag atg "
                            "JOIN tag t ON t.id = atg.tag_id WHERE atg.article_id = ?1 "
                            "ORDER BY t.name COLLATE NOCASE, t.id",
                            "article tags");
        if (auto failure = statement.failure()) {
            return failure;
        }
        if (auto failure = statement.bind(1, articleId)) {
            return failure;
        }
        while (true) {
            bool row = false;
            if (auto failure = statement.step(&row)) {
                return failure;
            }
            if (!row) {
                break;
            }
            tide::Tag tag;
            tag.id = statement.integer64(0);
            tag.name = statement.text(1);
            tag.color = statement.text(2);
            out->tags.append(tag);
        }
    }

    {
        Statement statement(db_,
                            "SELECT id, kind, target_lang, model, content, created_at "
                            "FROM article_ai WHERE article_id = ?1 ORDER BY created_at, id",
                            "article ai");
        if (auto failure = statement.failure()) {
            return failure;
        }
        if (auto failure = statement.bind(1, articleId)) {
            return failure;
        }
        while (true) {
            bool row = false;
            if (auto failure = statement.step(&row)) {
                return failure;
            }
            if (!row) {
                break;
            }
            tide::ArticleAiResult result;
            result.id = statement.integer64(0);
            result.articleId = articleId;
            result.kind = statement.text(1);
            result.targetLang = statement.text(2);
            result.model = statement.text(3);
            result.content = statement.text(4);
            result.createdAt = statement.integer64(5);
            out->aiResults.append(result);
        }
    }
    return std::nullopt;
}

std::optional<StorageError> ArticleRepository::markRead(const tide::Scope& scope,
                                                        const PageFilter& filter, qint64 readAt,
                                                        QVector<qint64>* ids) {
    PreparedQuery prepared;
    if (auto failure = buildMarkReadQuery(scope, readAt, filter, &prepared)) {
        return failure;
    }
    Statement statement(db_, prepared, "article mark read");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bindAll(prepared.binds)) {
        return failure;
    }
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) {
            return failure;
        }
        if (!row) {
            break;
        }
        ids->append(statement.integer64(0));
    }
    return std::nullopt;
}

std::optional<StorageError> ArticleRepository::undoMarkRead(const QVector<qint64>& ids,
                                                            UndoReport* report) {
    if (ids.isEmpty()) {
        return std::nullopt;
    }
    // One transaction for every chunk: an undo that restored half its ids would be a silent
    // correctness bug the toast could never show.
    Transaction transaction(db_, "article undo mark-read");
    if (auto failure = transaction.failure()) {
        return failure;
    }

    const qsizetype chunkSize = kInListChunk;
    for (qsizetype start = 0; start < ids.size(); start += chunkSize) {
        const qsizetype end = std::min(start + chunkSize, ids.size());
        QStringList placeholders;
        placeholders.reserve(end - start);
        for (qsizetype index = start; index < end; ++index) {
            placeholders << QStringLiteral("?%1").arg(index - start + 1);
        }
        const QString sql = QStringLiteral("UPDATE article SET is_read = 0, read_at = NULL "
                                           "WHERE id IN (%1)")
                                    .arg(placeholders.join(QStringLiteral(", ")));
        Statement statement(db_, sql, "article undo mark-read");
        if (auto failure = statement.failure()) {
            return failure;
        }
        for (qsizetype index = start; index < end; ++index) {
            if (auto failure = statement.bind(static_cast<int>(index - start + 1), ids.at(index))) {
                return failure;
            }
        }
        bool row = false;
        if (auto failure = statement.step(&row)) {
            return failure;
        }
        report->restored += changesOnConnection(db_);
        report->chunkSizes.append(static_cast<int>(end - start));
    }

    return transaction.commit();
}

std::optional<StorageError> ArticleRepository::setRead(qint64 articleId, bool isRead,
                                                       qint64 readAt) {
    Statement statement(db_, "UPDATE article SET is_read = ?1, read_at = ?2 WHERE id = ?3",
                        "article set read");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, isRead)) {
        return failure;
    }
    if (auto failure = isRead ? statement.bind(2, readAt) : statement.bindNull(2)) {
        return failure;
    }
    if (auto failure = statement.bind(3, articleId)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> ArticleRepository::setStarred(qint64 articleId, bool starred) {
    Statement statement(db_, "UPDATE article SET is_starred = ?1 WHERE id = ?2",
                        "article set starred");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, starred)) {
        return failure;
    }
    if (auto failure = statement.bind(2, articleId)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> ArticleRepository::setNote(qint64 articleId, const QString& note) {
    Statement statement(db_, "UPDATE article SET note = ?1 WHERE id = ?2", "article set note");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = bindNullIfEmpty(statement, 1, note)) {
        return failure;
    }
    if (auto failure = statement.bind(2, articleId)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> ArticleRepository::setHidden(qint64 articleId, bool hidden) {
    Statement statement(db_, "UPDATE article SET is_hidden = ?1 WHERE id = ?2",
                        "article set hidden");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, hidden)) {
        return failure;
    }
    if (auto failure = statement.bind(2, articleId)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> ArticleRepository::remove(qint64 articleId) {
    Statement statement(db_, "DELETE FROM article WHERE id = ?1", "article delete");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, articleId)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> ArticleRepository::existingIds(qint64 feedId,
                                                           const QVector<QString>& guids,
                                                           QHash<QString, qint64>* out) {
    // 02 §5.4 step 1. The IN list is chunked so a 300-item batch stays well under SQLite's
    // variable limit on any build, and the index is UNIQUE(feed_id, guid) — one lookup per guid.
    const qsizetype chunkSize = kInListChunk;
    for (qsizetype start = 0; start < guids.size(); start += chunkSize) {
        const qsizetype end = std::min(start + chunkSize, guids.size());
        QStringList placeholders;
        placeholders.reserve(end - start);
        for (qsizetype index = start; index < end; ++index) {
            placeholders << QStringLiteral("?%1").arg(index - start + 2);
        }
        const QString sql = QStringLiteral("SELECT guid, id FROM article "
                                           "WHERE feed_id = ?1 AND guid IN (%1)")
                                    .arg(placeholders.join(QStringLiteral(", ")));
        Statement statement(db_, sql, "article existing guids");
        if (auto failure = statement.failure()) {
            return failure;
        }
        if (auto failure = statement.bind(1, feedId)) {
            return failure;
        }
        for (qsizetype index = start; index < end; ++index) {
            const int position = static_cast<int>(index - start + 2);
            if (auto failure = statement.bind(position, guids.at(index))) {
                return failure;
            }
        }
        while (true) {
            bool row = false;
            if (auto failure = statement.step(&row)) {
                return failure;
            }
            if (!row) {
                break;
            }
            out->insert(statement.text(0), statement.integer64(1));
        }
    }
    return std::nullopt;
}

std::optional<StorageError> ArticleRepository::upsert(qint64 feedId, const IngestArticle& article,
                                                      qint64 fetchedAt, qint64 knownId,
                                                      UpsertOutcome* outcome) {
    // 02 §5.4 step 2. Never INSERT OR REPLACE: replacing the row changes its rowid and the
    // external-content FTS index keeps pointing at the old one.
    //
    // The DO UPDATE set deliberately excludes fetched_at (the 30-day unread protection is
    // anchored to the first ingest), is_read, is_starred, read_at, note and every extraction
    // column: a refresh must not undo what the reader did or redo what the extractor did.
    Statement statement(
            db_,
            "INSERT INTO article (feed_id, guid, url, title, author, published_at, fetched_at, "
            "summary, content_html, content_text, hash) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11) "
            "ON CONFLICT(feed_id, guid) DO UPDATE SET "
            "url = excluded.url, title = excluded.title, author = excluded.author, "
            "published_at = excluded.published_at, summary = excluded.summary, "
            "content_html = excluded.content_html, content_text = excluded.content_text, "
            "hash = excluded.hash "
            "WHERE article.title IS NOT excluded.title "
            "   OR article.content_html IS NOT excluded.content_html "
            "   OR article.content_text IS NOT excluded.content_text "
            "   OR article.summary IS NOT excluded.summary "
            "   OR article.url IS NOT excluded.url "
            "   OR article.author IS NOT excluded.author "
            "   OR article.hash IS NOT excluded.hash",
            "article upsert");
    if (auto failure = statement.failure()) {
        return failure;
    }
    const std::array<std::optional<StorageError>, 11> binds{
        statement.bind(1, feedId),
        statement.bind(2, article.guid),
        bindNullIfEmpty(statement, 3, article.url),
        bindNullIfEmpty(statement, 4, article.title),
        bindNullIfEmpty(statement, 5, article.author),
        // An item without a publication date is positioned at its fetch time, never at the
        // epoch: published_at is the keyset and retention sort key (02 §5.1, §6.1).
        statement.bind(6, article.publishedAt > 0 ? article.publishedAt : fetchedAt),
        statement.bind(7, fetchedAt),
        bindNullIfEmpty(statement, 8, article.summary),
        bindNullIfEmpty(statement, 9, article.contentHtml),
        bindNullIfEmpty(statement, 10, article.contentText),
        statement.bind(11, article.hash),
    };
    for (const auto& failure : binds) {
        if (failure.has_value()) {
            return failure;
        }
    }
    bool row = false;
    if (auto failure = statement.step(&row)) {
        return failure;
    }

    // 02 §5.4 step 3 — the pre-query decides insert vs existing, sqlite3_changes decides
    // updated vs unchanged. RETURNING is not used: with DO UPDATE ... WHERE false it reports no
    // row, so it cannot tell "unchanged" from "inserted" without a second statement.
    const int changes = changesOnConnection(db_);
    if (knownId == 0) {
        outcome->kind = UpsertOutcome::Kind::Inserted;
        // The FTS trigger inserts into article_fts with new.id as the rowid, and SQLite restores
        // last_insert_rowid() once a trigger ends, so this is the article's rowid. It is read
        // here, before replaceEnclosures() runs another INSERT on the connection.
        outcome->id = lastInsertRowId(db_);
        return std::nullopt;
    }
    outcome->id = knownId;
    outcome->kind = changes == 1 ? UpsertOutcome::Kind::Updated : UpsertOutcome::Kind::Unchanged;
    return std::nullopt;
}

std::optional<StorageError> ArticleRepository::replaceEnclosures(
        qint64 articleId, const QVector<tide::ParsedEnclosure>& enclosures) {
    const QVector<QString> urls = enclosureUrls(enclosures);

    {
        // 02 §5.4 step 3 / D-009.1 — a url the feed dropped has to disappear, otherwise the set
        // only ever grows across refreshes. With an empty new set that is every row.
        if (urls.isEmpty()) {
            Statement statement(db_, "DELETE FROM enclosure WHERE article_id = ?1",
                                "article enclosure clear");
            if (auto failure = statement.failure()) {
                return failure;
            }
            if (auto failure = statement.bind(1, articleId)) {
                return failure;
            }
            bool row = false;
            if (auto failure = statement.step(&row)) {
                return failure;
            }
        } else {
            QStringList placeholders;
            placeholders.reserve(urls.size());
            for (qsizetype index = 0; index < urls.size(); ++index) {
                placeholders << QStringLiteral("?%1").arg(index + 2);
            }
            const QString sql =
                    QStringLiteral("DELETE FROM enclosure WHERE article_id = ?1 AND url NOT IN "
                                   "(%1)")
                            .arg(placeholders.join(QStringLiteral(", ")));
            Statement statement(db_, sql, "article enclosure prune");
            if (auto failure = statement.failure()) {
                return failure;
            }
            if (auto failure = statement.bind(1, articleId)) {
                return failure;
            }
            for (qsizetype index = 0; index < urls.size(); ++index) {
                if (auto failure =
                            statement.bind(static_cast<int>(index + 2), urls.at(index))) {
                    return failure;
                }
            }
            bool row = false;
            if (auto failure = statement.step(&row)) {
                return failure;
            }
        }
    }

    for (const tide::ParsedEnclosure& enclosure : enclosures) {
        const QString url = enclosure.url.toString(QUrl::FullyEncoded);
        if (url.isEmpty()) {
            continue;
        }
        Statement statement(db_,
                            "INSERT OR IGNORE INTO enclosure "
                            "(article_id, url, mime, byte_length, title) "
                            "VALUES (?1, ?2, ?3, ?4, ?5)",
                            "article enclosure insert");
        if (auto failure = statement.failure()) {
            return failure;
        }
        if (auto failure = statement.bind(1, articleId)) {
            return failure;
        }
        if (auto failure = statement.bind(2, url)) {
            return failure;
        }
        if (auto failure = bindNullIfEmpty(statement, 3, enclosure.mime)) {
            return failure;
        }
        if (auto failure = bindNullIfNegative(statement, 4, enclosure.byteLength)) {
            return failure;
        }
        if (auto failure = bindNullIfEmpty(statement, 5, enclosure.title)) {
            return failure;
        }
        bool row = false;
        if (auto failure = statement.step(&row)) {
            return failure;
        }
    }
    return std::nullopt;
}

std::optional<StorageError> ArticleRepository::enclosureCount(qint64 articleId, int* count) {
    Statement statement(db_, "SELECT COUNT(*) FROM enclosure WHERE article_id = ?1",
                        "article enclosure count");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, articleId)) {
        return failure;
    }
    bool row = false;
    if (auto failure = statement.step(&row)) {
        return failure;
    }
    *count = row ? statement.integer(0) : 0;
    return std::nullopt;
}

std::optional<StorageError> ArticleRepository::retentionFeedCounts(
        qint64 protectCutoff, QVector<RetentionFeedCounts>* out) {
    // 02 §6.1 / D-014 — counted rows, not selected ones: the limit applies to everything a feed
    // keeps, so a feed whose protected rows already exceed it is skipped by the caller.
    Statement statement(db_,
                        "SELECT feed_id, COUNT(*), "
                        "       SUM(CASE WHEN is_starred = 1 "
                        "                 OR (is_read = 0 AND fetched_at > ?1) "
                        "                THEN 1 ELSE 0 END) "
                        "FROM article GROUP BY feed_id ORDER BY feed_id",
                        "retention feed counts");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, protectCutoff)) {
        return failure;
    }
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) {
            return failure;
        }
        if (!row) {
            break;
        }
        RetentionFeedCounts counts;
        counts.feedId = statement.integer64(0);
        counts.totalRows = statement.integer(1);
        counts.protectedRows = statement.integer(2);
        out->append(counts);
    }
    return std::nullopt;
}

std::optional<StorageError> ArticleRepository::retentionCandidates(qint64 feedId,
                                                                   qint64 protectCutoff,
                                                                   int limit,
                                                                   QVector<qint64>* ids) {
    Statement statement(db_,
                        QStringLiteral("SELECT id FROM article WHERE feed_id = ?1 AND %1 "
                                       "ORDER BY published_at ASC, id ASC LIMIT ?3")
                                .arg(retentionEligiblePredicate(2)),
                        "retention candidates");
    if (auto failure = statement.failure()) {
        return failure;
    }
    const std::array<std::optional<StorageError>, 3> binds{
        statement.bind(1, feedId),
        statement.bind(2, protectCutoff),
        statement.bind(3, limit),
    };
    for (const auto& failure : binds) {
        if (failure.has_value()) {
            return failure;
        }
    }
    return collectIds(statement, ids);
}

std::optional<StorageError> ArticleRepository::globalRetentionCandidates(qint64 protectCutoff,
                                                                         int limit,
                                                                         QVector<qint64>* ids) {
    Statement statement(db_,
                        QStringLiteral("SELECT id FROM article WHERE %1 "
                                       "ORDER BY published_at ASC, id ASC LIMIT ?2")
                                .arg(retentionEligiblePredicate(1)),
                        "global retention candidates");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, protectCutoff)) {
        return failure;
    }
    if (auto failure = statement.bind(2, limit)) {
        return failure;
    }
    return collectIds(statement, ids);
}

std::optional<StorageError> ArticleRepository::retentionDelete(const QVector<qint64>& ids,
                                                               qint64 protectCutoff,
                                                               QVector<qint64>* removed) {
    if (ids.isEmpty()) {
        return std::nullopt;
    }
    QStringList placeholders;
    placeholders.reserve(ids.size());
    for (qsizetype index = 0; index < ids.size(); ++index) {
        placeholders << QStringLiteral("?%1").arg(index + 1);
    }
    const QString sql =
            QStringLiteral("DELETE FROM article WHERE id IN (%1) AND %2 RETURNING id")
                    .arg(placeholders.join(QStringLiteral(", ")),
                         retentionEligiblePredicate(static_cast<int>(ids.size() + 1)));
    Statement statement(db_, sql, "retention delete");
    if (auto failure = statement.failure()) {
        return failure;
    }
    for (qsizetype index = 0; index < ids.size(); ++index) {
        if (auto failure = statement.bind(static_cast<int>(index + 1), ids.at(index))) {
            return failure;
        }
    }
    if (auto failure = statement.bind(static_cast<int>(ids.size() + 1), protectCutoff)) {
        return failure;
    }
    return collectIds(statement, removed);
}

}  // namespace tide::storage
