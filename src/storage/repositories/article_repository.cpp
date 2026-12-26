#include "storage/repositories/article_repository.h"

#include <QStringList>

#include <algorithm>
#include <array>

#include "storage/repositories/article_list_repository.h"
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
        item.searchSnippet = statement.text(ListSnippet)
                                     .toHtmlEscaped()
                                     .replace(QChar(2), QStringLiteral("<b>"))
                                     .replace(QChar(3), QStringLiteral("</b>"));
        item.searchRank = statement.real(ListRank);
    }
    return item;
}

// Every IN list this repository builds is bounded by the undo block size: that keeps a
// 300-item ingest well under any SQLite build's variable limit.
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

// The two hard protection rules, spelled once and ANDed into every retention statement: never
// delete `is_starred = 1`, never delete `is_read = 0 AND fetched_at > cutoff`. The cutoff
// bind belongs to the caller, so its placeholder index is a parameter.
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

std::optional<StorageError> ArticleRepository::page(const tide::ArticleQuery& query,
                                                    const PageFilter& filter,
                                                    int duplicateWindowHours,
                                                    QVector<ArticleListItem>* out) {
    tide::ArticleQuery rows = query;
    rows.collapseDuplicates = false;
    if (!query.collapseDuplicates || query.sort == tide::SortOrder::RelevanceAsc) {
        return page(rows, filter, out);
    }
    // Row lists narrow the page, not the view the groups are formed in.
    PageFilter view = filter;
    view.ids.clear();
    view.hashes.clear();
    ArticleListRepository groups(db_);
    int wanted = query.limit;
    while (true) {
        QVector<ArticleListItem> chunk;
        if (auto failure = page(rows, filter, &chunk)) return failure;
        if (chunk.isEmpty()) return std::nullopt;

        QStringList hashes;
        for (const ArticleListItem& item : std::as_const(chunk)) hashes.append(item.hash);
        hashes.removeDuplicates();
        QVector<ArticleListItem> copies;
        if (auto failure = groups.sameHash(query.scope, view, hashes, &copies)) return failure;
        QVector<DuplicateKey> keys;
        keys.reserve(copies.size());
        for (const ArticleListItem& item : std::as_const(copies)) {
            keys.append(DuplicateKey{item.id, item.feedId, item.hash, item.publishedAt});
        }
        const DuplicateGroups grouped =
                groupDuplicates(keys, qint64{std::max(duplicateWindowHours, 0)} * 3600);

        for (ArticleListItem& item : chunk) {
            if (grouped.primaryOf.value(item.id, item.id) != item.id) continue;
            item.duplicateCount = grouped.count.value(item.id, 0);
            out->append(item);
            if (--wanted == 0) return std::nullopt;
        }
        if (chunk.size() < query.limit) return std::nullopt;
        rows.cursor = tide::KeysetCursor::forDate(chunk.last().publishedAt, chunk.last().id);
    }
}

std::optional<StorageError> ArticleRepository::count(const tide::Scope& scope,
                                                     const PageFilter& filter, int* out) {
    PreparedQuery prepared;
    if (auto failure = buildCountQuery(scope, filter, &prepared)) {
        return failure;
    }
    Statement statement(db_, prepared, "article count");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bindAll(prepared.binds)) {
        return failure;
    }
    bool row = false;
    if (auto failure = statement.step(&row)) {
        return failure;
    }
    *out = row ? statement.integer(0) : 0;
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
    // The IN list is chunked so a 300-item batch stays well under SQLite's variable limit on any
    // build, and the index is UNIQUE(feed_id, guid) — one lookup per guid.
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
    // Never INSERT OR REPLACE: replacing the row changes its rowid and the external-content FTS
    // index keeps pointing at the old one.
    //
    // The DO UPDATE set deliberately excludes fetched_at (the 30-day unread protection is
    // anchored to the first ingest), is_read, is_starred, read_at, note and every extraction
    // column: a refresh must not undo what the reader did or redo what the extractor did. For the
    // same reason a teaser never overwrites the searchable text that extraction put in its place.
    Statement statement(
            db_,
            "INSERT INTO article (feed_id, guid, url, title, author, published_at, fetched_at, "
            "summary, content_html, content_text, hash, word_count) "
            "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12) "
            "ON CONFLICT(feed_id, guid) DO UPDATE SET "
            "url = excluded.url, title = excluded.title, author = excluded.author, "
            "published_at = CASE WHEN ?13 THEN excluded.published_at ELSE published_at END, "
            "summary = excluded.summary, content_html = excluded.content_html, "
            "content_text = CASE WHEN extract_status = 1 AND excluded.word_count < ?14 "
            "               THEN content_text ELSE excluded.content_text END, "
            "word_count = CASE WHEN extract_status = 1 AND excluded.word_count < ?14 "
            "             THEN word_count ELSE excluded.word_count END, "
            "hash = excluded.hash "
            "WHERE article.title IS NOT excluded.title "
            "   OR article.content_html IS NOT excluded.content_html "
            "   OR (article.content_text IS NOT excluded.content_text "
            "       AND NOT (article.extract_status = 1 AND excluded.word_count < ?14)) "
            "   OR article.summary IS NOT excluded.summary "
            "   OR article.url IS NOT excluded.url "
            "   OR article.author IS NOT excluded.author "
            "   OR article.hash IS NOT excluded.hash",
            "article upsert");
    if (auto failure = statement.failure()) {
        return failure;
    }
    const std::array<std::optional<StorageError>, 14> binds{
        statement.bind(1, feedId),
        statement.bind(2, article.guid),
        bindNullIfEmpty(statement, 3, article.url),
        bindNullIfEmpty(statement, 4, article.title),
        bindNullIfEmpty(statement, 5, article.author),
        // An item without a publication date is positioned at its fetch time, never at the
        // epoch: published_at is the keyset and retention sort key.
        statement.bind(6, article.publishedAt > 0 ? article.publishedAt : fetchedAt),
        statement.bind(7, fetchedAt),
        bindNullIfEmpty(statement, 8, article.summary),
        bindNullIfEmpty(statement, 9, article.contentHtml),
        bindNullIfEmpty(statement, 10, article.contentText),
        statement.bind(11, article.hash),
        statement.bind(12, article.wordCount),
        statement.bind(13, article.publishedAt > 0),
        statement.bind(14, kThinArticleWords),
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

    // The pre-query decides insert vs existing, sqlite3_changes decides updated vs unchanged.
    // RETURNING is not used: with DO UPDATE ... WHERE false it reports no row, so it cannot
    // tell "unchanged" from "inserted" without a second statement.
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
        // A url the feed dropped has to disappear, otherwise the set only ever grows across
        // refreshes. With an empty new set that is every row.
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
                            "INSERT INTO enclosure (article_id, url, mime, byte_length, title) "
                            "VALUES (?1, ?2, ?3, ?4, ?5) "
                            "ON CONFLICT(article_id, url) DO UPDATE SET "
                            "mime = COALESCE(excluded.mime, mime), "
                            "byte_length = COALESCE(excluded.byte_length, byte_length), "
                            "title = COALESCE(excluded.title, title)",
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

std::optional<StorageError> ArticleRepository::extractionCandidates(
        const QVector<qint64>& ids, QVector<ExtractionCandidate>* out) {
    QVector<qint64> ordered = ids;
    std::sort(ordered.begin(), ordered.end());
    for (qsizetype start = 0; start < ordered.size(); start += kInListChunk) {
        const qsizetype count = std::min(kInListChunk, ordered.size() - start);
        QStringList placeholders;
        for (qsizetype index = 1; index <= count; ++index) {
            placeholders << QStringLiteral("?%1").arg(index);
        }
        Statement statement(db_,
                            QStringLiteral("SELECT id, feed_id, url, word_count, "
                                           "substr(content_text, -80), extract_status "
                                           "FROM article WHERE is_hidden = 0 AND id IN (%1) "
                                           "ORDER BY id")
                                    .arg(placeholders.join(QStringLiteral(", "))),
                            "extraction candidates");
        if (auto failure = statement.failure()) return failure;
        for (qsizetype index = 0; index < count; ++index) {
            if (auto failure = statement.bind(static_cast<int>(index + 1),
                                              ordered.at(start + index))) {
                return failure;
            }
        }
        while (true) {
            bool row = false;
            if (auto failure = statement.step(&row)) return failure;
            if (!row) break;
            ExtractionCandidate candidate;
            candidate.id = statement.integer64(0);
            candidate.feedId = statement.integer64(1);
            candidate.url = statement.text(2);
            candidate.wordCount = statement.integer(3);
            candidate.textTail = statement.text(4);
            candidate.status = extractStatusFromInt(statement.integer(5));
            out->append(candidate);
        }
    }
    return std::nullopt;
}

std::optional<StorageError> ArticleRepository::saveExtraction(qint64 articleId,
                                                              const ExtractionResult& result) {
    if (result.status != ExtractStatus::Succeeded) {
        Statement statement(db_,
                            "UPDATE article SET extract_status = ?2, extracted_at = ?3 "
                            "WHERE id = ?1 AND extract_status <> 1",
                            "article extraction failure");
        if (auto failure = statement.failure()) return failure;
        if (auto failure = statement.bindAll(
                    {articleId, static_cast<int>(result.status), result.extractedAt})) {
            return failure;
        }
        bool row = false;
        return statement.step(&row);
    }
    Statement statement(db_,
                        "UPDATE article SET extract_status = 1, extracted_at = ?2, "
                        "extracted_html = ?3, "
                        "content_text = CASE WHEN word_count < ?6 THEN ?4 ELSE content_text END, "
                        "word_count = CASE WHEN word_count < ?6 THEN ?5 ELSE word_count END "
                        "WHERE id = ?1",
                        "article extraction");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bindAll({articleId, result.extractedAt, result.html, result.text,
                                          result.wordCount, kThinArticleWords})) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> ArticleRepository::retentionFeedCounts(
        qint64 protectCutoff, QVector<RetentionFeedCounts>* out) {
    // Counted rows, not selected ones: the limit applies to everything a feed keeps, so a feed
    // whose protected rows already exceed it is skipped by the caller.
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
