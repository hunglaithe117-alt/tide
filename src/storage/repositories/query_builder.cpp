#include "storage/repositories/query_builder.h"

#include <QStringList>

#include "core/types.h"

namespace tide::storage {
namespace {

using tide::ArticleQuery;
using tide::KeysetCursor;
using tide::Scope;
using tide::SortOrder;

// 02 §5.3 — the four weights are title 5, body 1, author 2, note 3, in the FTS5 column order.
const QString kRankExpression = QStringLiteral("bm25(article_fts, 5.0, 1.0, 2.0, 3.0)");
const QString kSnippetExpression =
        QStringLiteral("snippet(article_fts, 1, '<b>', '</b>', '…', 20) AS snippet");

StorageError queryError(const QString& context, const QString& message) {
    // The frozen StorageErrorCode has no "invalid query" member, so Statement carries the
    // message and the context names the builder that rejected the request.
    return StorageError{StorageErrorCode::Statement, message, context};
}

// 02 §1.1 — the only columns an article list may read. content_html never appears, and
// content_text appears exactly once, inside the excerpt fallback the spec mandates.
QString pageColumns() {
    return QStringLiteral(
            "a.id, a.feed_id, COALESCE(NULLIF(f.custom_title, ''), f.title) AS feed_title, "
            "a.title, substr(COALESCE(a.summary, a.content_text, ''), 1, 240) AS excerpt, "
            "a.author, a.hash, a.published_at, a.is_read, a.is_starred, "
            "(a.note IS NOT NULL AND a.note <> '') AS has_note, "
            "EXISTS(SELECT 1 FROM enclosure e WHERE e.article_id = a.id) AS has_enclosure, "
            "EXISTS(SELECT 1 FROM article_tag tg WHERE tg.article_id = a.id) AS has_tags");
}

QString searchColumns() {
    return pageColumns() + QStringLiteral(", ") + kSnippetExpression + QStringLiteral(", ")
           + kRankExpression + QStringLiteral(" AS rank");
}

// 02 §5.1 — the cycle-safe descendant walk. `depth` is capped by core::kMaxFolderDepth, so a
// deeper tree is silently truncated here: OPML import (T3.5) and folder moves (T5.2) must refuse
// the depth rather than rely on this query. Interpolating the constant is safe; it is not input.
QString folderTreeCte(const QString& rootPlaceholder) {
    return QStringLiteral(
                   "WITH RECURSIVE tree(id, depth) AS (\n"
                   "  SELECT id, 0 FROM folder WHERE id = %1\n"
                   "  UNION ALL\n"
                   "  SELECT f.id, t.depth + 1 FROM folder f JOIN tree t ON f.parent_id = t.id\n"
                   "  WHERE t.depth < %2\n"
                   ") ")
            .arg(rootPlaceholder, QString::number(tide::core::kMaxFolderDepth));
}

// Collects placeholders in the order they appear in the statement text, so the bind vector and
// the ?N numbering cannot drift apart.
class Binds {
public:
    QString add(const QVariant& value) {
        values_.append(value);
        return QStringLiteral("?%1").arg(values_.size());
    }

    const QVector<QVariant>& values() const noexcept { return values_; }

private:
    QVector<QVariant> values_;
};

// What a scope contributes to a page query: an optional CTE, the FROM clause, and the WHERE
// terms that are part of the scope rather than the cursor.
struct ScopeClause {
    QString cte;
    QString from;
    QStringList terms;
};

struct ScopeBuild {
    ScopeClause clause;
    std::optional<StorageError> error;
};

ScopeBuild pageScopeClause(const Scope& scope, const PageFilter& filter, Binds& binds) {
    ScopeBuild build;
    switch (scope.kind) {
        case Scope::Kind::All:
            build.clause.from = QStringLiteral("FROM article a");
            break;
        case Scope::Kind::Unread:
            build.clause.from = QStringLiteral("FROM article a");
            build.clause.terms << QStringLiteral("a.is_read = 0");
            break;
        case Scope::Kind::Starred:
            build.clause.from = QStringLiteral("FROM article a");
            build.clause.terms << QStringLiteral("a.is_starred = 1");
            break;
        case Scope::Kind::Today:
            if (filter.todayStart <= 0) {
                build.error = queryError(QStringLiteral("build page query"),
                                         QStringLiteral("Today scope needs todayStart"));
                return build;
            }
            build.clause.from = QStringLiteral("FROM article a");
            build.clause.terms
                    << QStringLiteral("a.published_at >= %1").arg(binds.add(filter.todayStart));
            break;
        case Scope::Kind::Feed:
            build.clause.from = QStringLiteral("FROM article a");
            build.clause.terms << QStringLiteral("a.feed_id = %1").arg(binds.add(scope.id));
            break;
        case Scope::Kind::Folder: {
            build.clause.from
                    = QStringLiteral("FROM article a INDEXED BY idx_article_page");
            if (scope.recursive) {
                build.clause.cte = folderTreeCte(binds.add(scope.id));
                build.clause.terms
                        << QStringLiteral("f.folder_id IN (SELECT id FROM tree)");
            } else {
                build.clause.terms
                        << QStringLiteral("f.folder_id = %1").arg(binds.add(scope.id));
            }
            break;
        }
        case Scope::Kind::Tag:
            // INDEXED BY is what keeps the tag predicate from turning the page into a temporary
            // B-tree sort (T1.5 correction 2); the EXISTS probe costs one rowid lookup.
            build.clause.from = QStringLiteral("FROM article a INDEXED BY idx_article_page");
            build.clause.terms
                    << QStringLiteral("EXISTS (SELECT 1 FROM article_tag tg "
                                      "WHERE tg.article_id = a.id AND tg.tag_id = %1)")
                               .arg(binds.add(scope.id));
            break;
        case Scope::Kind::Search:
        case Scope::Kind::Digest:
            // Search has its own projection (snippet/rank) and Digest is assembled by phase 6;
            // neither is a date-ordered page.
            build.error = queryError(QStringLiteral("build page query"),
                                     QStringLiteral("scope %1 is not a date page")
                                             .arg(static_cast<int>(scope.kind)));
            return build;
    }
    return build;
}

void appendFilters(const Scope& scope, const PageFilter& filter, QStringList* terms) {
    if (filter.unreadOnly && scope.kind != Scope::Kind::Unread) {
        *terms << QStringLiteral("a.is_read = 0");
    }
    if (filter.starredOnly && scope.kind != Scope::Kind::Starred) {
        *terms << QStringLiteral("a.is_starred = 1");
    }
}

std::optional<StorageError> checkLimit(int limit) {
    if (limit <= 0 || limit > kMaxPageLimit) {
        return queryError(QStringLiteral("build page query"),
                          QStringLiteral("limit %1 is outside 1..%2")
                                  .arg(limit)
                                  .arg(kMaxPageLimit));
    }
    return std::nullopt;
}

// Keyset predicate for the date order (02 §5.1): strictly older, or the same second with a
// smaller id. Without a cursor the first page simply starts at the top of the index.
QString dateCursorTerm(const std::optional<KeysetCursor>& cursor, Binds& binds) {
    if (!cursor.has_value()) {
        return {};
    }
    const QString published = binds.add(cursor->publishedAt);
    const QString id = binds.add(cursor->id);
    return QStringLiteral("(a.published_at < %1 OR (a.published_at = %1 AND a.id < %2))")
            .arg(published, id);
}

std::optional<StorageError> buildSearch(const ArticleQuery& query, const PageFilter& filter,
                                        PreparedQuery* out) {
    if (query.scope.searchQuery.trimmed().isEmpty()) {
        return queryError(QStringLiteral("build search query"),
                          QStringLiteral("Search scope needs an FTS5 MATCH expression"));
    }

    Binds binds;
    QStringList terms;
    terms << QStringLiteral("article_fts MATCH %1").arg(binds.add(query.scope.searchQuery));
    terms << QStringLiteral("a.is_hidden = 0");
    if (filter.unreadOnly) {
        terms << QStringLiteral("a.is_read = 0");
    }
    if (filter.starredOnly) {
        terms << QStringLiteral("a.is_starred = 1");
    }

    QString order;
    if (query.sort == SortOrder::RelevanceAsc) {
        if (query.cursor.has_value()) {
            // 02 §5.3 — relevance paging resumes after the last row's rank, with the id
            // breaking exact ties.
            const QString rank = binds.add(query.cursor->rank);
            const QString id = binds.add(query.cursor->id);
            terms << QStringLiteral("(%1 > %2 OR (%1 = %2 AND a.id < %3))")
                             .arg(kRankExpression, rank, id);
        }
        order = QStringLiteral("ORDER BY rank ASC, a.id DESC");
    } else {
        const QString cursorTerm = dateCursorTerm(query.cursor, binds);
        if (!cursorTerm.isEmpty()) {
            terms << cursorTerm;
        }
        order = QStringLiteral("ORDER BY a.published_at DESC, a.id DESC");
    }

    const QString limit = binds.add(query.limit);
    out->sql = QStringLiteral("SELECT %1\n"
                              "FROM article_fts\n"
                              "JOIN article a ON a.id = article_fts.rowid\n"
                              "JOIN feed f ON f.id = a.feed_id\n"
                              "WHERE %2\n"
                              "%3\n"
                              "LIMIT %4")
                        .arg(searchColumns(), terms.join(QStringLiteral("\n  AND ")), order, limit);
    out->binds = binds.values();
    return std::nullopt;
}

// Mark-read accepts the views that have a row predicate (02 §5.5). Search and Digest do not: a
// search result set is marked row by row by phase 5, and Digest is not a stored view.
std::optional<StorageError> markReadScope(const Scope& scope, const PageFilter& filter,
                                          Binds& binds, QString* cte, QStringList* terms) {
    switch (scope.kind) {
        case Scope::Kind::All:
        case Scope::Kind::Unread:
            return std::nullopt;
        case Scope::Kind::Starred:
            // 02 §5.5 — the Starred view marks only the rows it shows. Without this the UPDATE
            // fell through to "every unread row in the database".
            *terms << QStringLiteral("is_starred = 1");
            return std::nullopt;
        case Scope::Kind::Today:
            if (filter.todayStart <= 0) {
                return queryError(QStringLiteral("build mark-read"),
                                  QStringLiteral("Today scope needs todayStart"));
            }
            *terms << QStringLiteral("published_at >= %1").arg(binds.add(filter.todayStart));
            return std::nullopt;
        case Scope::Kind::Feed:
            *terms << QStringLiteral("feed_id = %1").arg(binds.add(scope.id));
            return std::nullopt;
        case Scope::Kind::Folder:
            if (scope.recursive) {
                // The CTE yields folder ids; the article predicate needs the feeds inside them.
                *cte = folderTreeCte(binds.add(scope.id));
                *terms << QStringLiteral(
                                  "feed_id IN (SELECT id FROM feed WHERE folder_id IN "
                                  "(SELECT id FROM tree))");
            } else {
                *terms << QStringLiteral(
                                  "feed_id IN (SELECT id FROM feed WHERE folder_id = %1)")
                                  .arg(binds.add(scope.id));
            }
            return std::nullopt;
        case Scope::Kind::Tag:
            *terms << QStringLiteral(
                              "id IN (SELECT article_id FROM article_tag WHERE tag_id = %1)")
                              .arg(binds.add(scope.id));
            return std::nullopt;
        case Scope::Kind::Search:
        case Scope::Kind::Digest:
            return queryError(QStringLiteral("build mark-read"),
                              QStringLiteral("scope %1 cannot be marked read as a whole")
                                      .arg(static_cast<int>(scope.kind)));
    }
    return queryError(QStringLiteral("build mark-read"), QStringLiteral("unknown scope"));
}

}  // namespace

QString verifiedQueryName(VerifiedQuery query) {
    switch (query) {
        case VerifiedQuery::GlobalPage:
            return QStringLiteral("global_page");
        case VerifiedQuery::GlobalFirstPage:
            return QStringLiteral("global_first_page");
        case VerifiedQuery::FeedPage:
            return QStringLiteral("feed_page");
        case VerifiedQuery::FolderPage:
            return QStringLiteral("folder_page");
        case VerifiedQuery::FolderUnreadPage:
            return QStringLiteral("folder_unread_page");
        case VerifiedQuery::TagPage:
            return QStringLiteral("tag_page");
        case VerifiedQuery::UnreadPage:
            return QStringLiteral("unread_page");
        case VerifiedQuery::StarredPage:
            return QStringLiteral("starred_page");
        case VerifiedQuery::FeedStarredPage:
            return QStringLiteral("feed_starred_page");
        case VerifiedQuery::UnreadCounts:
            return QStringLiteral("unread_counts");
        case VerifiedQuery::SearchRelevance:
            return QStringLiteral("search_relevance");
        case VerifiedQuery::SearchDate:
            return QStringLiteral("search_date");
        case VerifiedQuery::MarkReadAll:
            return QStringLiteral("mark_read_all");
        case VerifiedQuery::MarkReadFeed:
            return QStringLiteral("mark_read_feed");
        case VerifiedQuery::Count:
            break;
    }
    return QStringLiteral("unknown");
}

std::optional<StorageError> buildPageQuery(const ArticleQuery& query, const PageFilter& filter,
                                           PreparedQuery* out) {
    if (auto failure = checkLimit(query.limit)) {
        return failure;
    }
    if (query.collapseDuplicates) {
        // Duplicate collapse needs the window function over `article.hash` that the list model
        // applies (05 §3.2); a page query that ignored the flag would silently show duplicates.
        // Failing here makes phase 4 discover the gap at wiring time, not in a screenshot.
        return queryError(QStringLiteral("build page query"),
                          QStringLiteral("collapseDuplicates is applied by the article model, "
                                         "not by a page query"));
    }
    if (query.scope.kind == Scope::Kind::Search) {
        return buildSearch(query, filter, out);
    }
    if (query.scope.kind == Scope::Kind::Digest) {
        return queryError(QStringLiteral("build page query"),
                          QStringLiteral("Digest is not a stored page; phase 6 assembles it"));
    }
    if (query.sort != SortOrder::PublishedDesc) {
        return queryError(QStringLiteral("build page query"),
                          QStringLiteral("relevance order is only valid for Search scope"));
    }

    Binds binds;
    ScopeBuild scope = pageScopeClause(query.scope, filter, binds);
    if (scope.error.has_value()) {
        return scope.error;
    }

    QStringList terms;
    terms << QStringLiteral("a.is_hidden = 0");
    terms.append(scope.clause.terms);
    appendFilters(query.scope, filter, &terms);
    const QString cursorTerm = dateCursorTerm(query.cursor, binds);
    if (!cursorTerm.isEmpty()) {
        terms << cursorTerm;
    }

    const QString limit = binds.add(query.limit);
    out->sql = QStringLiteral("%1SELECT %2\n"
                              "%3\n"
                              "JOIN feed f ON f.id = a.feed_id\n"
                              "WHERE %4\n"
                              "ORDER BY a.published_at DESC, a.id DESC\n"
                              "LIMIT %5")
                       .arg(scope.clause.cte, pageColumns(), scope.clause.from,
                            terms.join(QStringLiteral("\n  AND ")), limit);
    out->binds = binds.values();
    return std::nullopt;
}

PreparedQuery buildUnreadCountsQuery() {
    PreparedQuery query;
    query.sql = QStringLiteral("SELECT feed_id, COUNT(*)\n"
                               "FROM article\n"
                               "WHERE is_read = 0 AND is_hidden = 0\n"
                               "GROUP BY feed_id");
    return query;
}

std::optional<StorageError> buildMarkReadQuery(const Scope& scope, qint64 readAt,
                                               const PageFilter& filter, PreparedQuery* out) {
    Binds binds;
    QString cte;
    QStringList terms;
    // The CTE binds its root id before the SET clause appears in the text, so the scope is built
    // first and read_at takes the next number.
    if (auto failure = markReadScope(scope, filter, binds, &cte, &terms)) {
        return failure;
    }
    const QString readAtPlaceholder = binds.add(readAt);

    terms << QStringLiteral("is_read = 0");
    terms << QStringLiteral("is_hidden = 0");
    if (filter.starredOnly && scope.kind != Scope::Kind::Starred) {
        terms << QStringLiteral("is_starred = 1");
    }

    out->sql = QStringLiteral("%1UPDATE article\n"
                              "SET is_read = 1, read_at = %2\n"
                              "WHERE %3\n"
                              "RETURNING id")
                       .arg(cte, readAtPlaceholder, terms.join(QStringLiteral("\n  AND ")));
    out->binds = binds.values();
    return std::nullopt;
}

std::optional<StorageError> buildVerifiedQuery(VerifiedQuery query, PreparedQuery* out) {
    // Representative values, not data: EXPLAIN QUERY PLAN compiles the statement without
    // reading a row, so the plan depends on the schema and the SQL, never on these numbers.
    constexpr qint64 kCursorPublishedAt = 1700000000;
    constexpr qint64 kCursorId = 42;
    constexpr qint64 kReadAt = 1700000000;

    const PageFilter noFilter;
    PageFilter unread;
    unread.unreadOnly = true;
    PageFilter starred;
    starred.starredOnly = true;

    ArticleQuery page;
    page.limit = kDefaultPageLimit;
    page.cursor = KeysetCursor::forDate(kCursorPublishedAt, kCursorId);

    ArticleQuery search;
    search.scope = Scope::search(QStringLiteral("\"alpha\""));
    search.limit = kDefaultPageLimit;

    switch (query) {
        case VerifiedQuery::GlobalPage:
            return buildPageQuery(page, noFilter, out);
        case VerifiedQuery::GlobalFirstPage:
            page.cursor.reset();
            return buildPageQuery(page, noFilter, out);
        case VerifiedQuery::FeedPage:
            page.scope = Scope::feed(1);
            return buildPageQuery(page, noFilter, out);
        case VerifiedQuery::FolderPage:
            page.scope = Scope::folder(1, true);
            return buildPageQuery(page, noFilter, out);
        case VerifiedQuery::FolderUnreadPage:
            page.scope = Scope::folder(1, true);
            return buildPageQuery(page, unread, out);
        case VerifiedQuery::TagPage:
            page.scope = Scope::tag(1);
            return buildPageQuery(page, noFilter, out);
        case VerifiedQuery::UnreadPage:
            page.scope = Scope::unread();
            return buildPageQuery(page, noFilter, out);
        case VerifiedQuery::StarredPage:
            page.scope = Scope::starred();
            return buildPageQuery(page, noFilter, out);
        case VerifiedQuery::FeedStarredPage:
            page.scope = Scope::feed(1);
            return buildPageQuery(page, starred, out);
        case VerifiedQuery::UnreadCounts:
            *out = buildUnreadCountsQuery();
            return std::nullopt;
        case VerifiedQuery::SearchRelevance:
            search.sort = SortOrder::RelevanceAsc;
            return buildPageQuery(search, noFilter, out);
        case VerifiedQuery::SearchDate:
            search.sort = SortOrder::PublishedDesc;
            search.cursor = KeysetCursor::forDate(kCursorPublishedAt, kCursorId);
            return buildPageQuery(search, noFilter, out);
        case VerifiedQuery::MarkReadAll:
            return buildMarkReadQuery(Scope::all(), kReadAt, noFilter, out);
        case VerifiedQuery::MarkReadFeed:
            return buildMarkReadQuery(Scope::feed(1), kReadAt, noFilter, out);
        case VerifiedQuery::Count:
            break;
    }
    return queryError(QStringLiteral("build verified query"),
                      QStringLiteral("unknown verified query"));
}

}  // namespace tide::storage
