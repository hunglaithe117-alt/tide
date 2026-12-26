#include "storage/repositories/query_builder.h"

#include <QStringList>

#include "core/types.h"

namespace tide::storage {
namespace {

using tide::ArticleQuery;
using tide::KeysetCursor;
using tide::Scope;
using tide::SortOrder;

// bm25 weights are title 5, body 1, author 2, note 3, in the FTS5 column order. tide_rank is
// bm25 in the same order, cheaper for a single term (storage/search_rank.h).
const QString kRankExpression = QStringLiteral("tide_rank(article_fts, 5.0, 1.0, 2.0, 3.0)");

StorageError queryError(const QString& context, const QString& message) {
    // The frozen StorageErrorCode has no "invalid query" member, so Statement carries the
    // message and the context names the builder that rejected the request.
    return StorageError{StorageErrorCode::Statement, message, context};
}

// The only columns an article list may read. content_html never appears, and content_text
// appears exactly once, inside the summary-NULL fallback subquery so covering indexes avoid
// reading article overflow pages when summary is present.
QString pageColumns() {
    return QStringLiteral(
            "a.id, a.feed_id, COALESCE(NULLIF(f.custom_title, ''), f.title) AS feed_title, "
            "a.title, "
            "CASE WHEN a.summary IS NOT NULL THEN substr(a.summary, 1, 240) "
            "ELSE COALESCE((SELECT substr(b.content_text, 1, 240) FROM article b "
            "WHERE b.id = a.id), '') END AS excerpt, "
            "a.author, a.hash, a.published_at, a.is_read, a.is_starred, "
            "(a.id IN (SELECT id FROM article WHERE note IS NOT NULL AND note <> '')) AS has_note, "
            "EXISTS(SELECT 1 FROM enclosure e WHERE e.article_id = a.id) AS has_enclosure, "
            "EXISTS(SELECT 1 FROM article_tag tg WHERE tg.article_id = a.id) AS has_tags");
}

// The cycle-safe descendant walk. `depth` is capped by core::kMaxFolderDepth, so a deeper
// tree is silently truncated here: OPML import and folder moves must refuse the depth rather
// than rely on this query. Interpolating the constant is safe; it is not input.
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
            build.clause.from = QStringLiteral("FROM article a INDEXED BY idx_article_page_cover");
            break;
        case Scope::Kind::Unread:
            build.clause.from = QStringLiteral("FROM article a INDEXED BY idx_article_page_cover");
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
            build.clause.from = QStringLiteral("FROM article a INDEXED BY idx_article_page_cover");
            build.clause.terms
                    << QStringLiteral("a.published_at >= %1").arg(binds.add(filter.todayStart));
            break;
        case Scope::Kind::Feed:
            build.clause.from = QStringLiteral("FROM article a INDEXED BY idx_article_feed_cover");
            build.clause.terms << QStringLiteral("a.feed_id = %1").arg(binds.add(scope.id));
            break;
        case Scope::Kind::Folder: {
            build.clause.from
                    = QStringLiteral("FROM article a INDEXED BY idx_article_page_cover");
            if (scope.recursive) {
                build.clause.cte = folderTreeCte(binds.add(scope.id));
                build.clause.terms
                        << QStringLiteral("a.feed_id IN (SELECT id FROM feed "
                                          "WHERE folder_id IN (SELECT id FROM tree))");
            } else {
                build.clause.terms
                        << QStringLiteral("a.feed_id IN (SELECT id FROM feed "
                                          "WHERE folder_id = %1)")
                                   .arg(binds.add(scope.id));
            }
            break;
        }
        case Scope::Kind::Tag:
            // INDEXED BY is what keeps the tag predicate from turning the page into a temporary
            // B-tree sort; the EXISTS probe costs one rowid lookup.
            build.clause.from = QStringLiteral("FROM article a INDEXED BY idx_article_page_cover");
            build.clause.terms
                    << QStringLiteral("EXISTS (SELECT 1 FROM article_tag tg "
                                      "WHERE tg.article_id = a.id AND tg.tag_id = %1)")
                               .arg(binds.add(scope.id));
            break;
        case Scope::Kind::Search:
        case Scope::Kind::Digest:
            // Search has its own projection (snippet/rank) and Digest is not a stored view;
            // neither is a date-ordered page.
            build.error = queryError(QStringLiteral("build page query"),
                                     QStringLiteral("scope %1 is not a date page")
                                             .arg(static_cast<int>(scope.kind)));
            return build;
    }
    return build;
}

// One bind per value: the lists are bounded by the page limit.
template <typename List>
QString inList(const List& values, Binds& binds) {
    QStringList placeholders;
    placeholders.reserve(values.size());
    for (const auto& value : values) placeholders << binds.add(value);
    return placeholders.join(QStringLiteral(", "));
}

std::optional<StorageError> checkRowLists(const PageFilter& filter) {
    if (filter.ids.size() <= kMaxPageLimit && filter.hashes.size() <= kMaxPageLimit) {
        return std::nullopt;
    }
    return queryError(QStringLiteral("build page query"),
                      QStringLiteral("at most %1 ids or hashes per query").arg(kMaxPageLimit));
}

void appendFilters(const Scope& scope, const PageFilter& filter, Binds& binds,
                   QStringList* terms) {
    for (const QString& literal : filter.literals) *terms << literalTermSql(binds.add(literal));
    if (filter.readOnly) *terms << QStringLiteral("a.is_read = 1");
    if (filter.notedOnly) *terms << QStringLiteral("a.note IS NOT NULL AND a.note <> ''");
    if (filter.feedId != 0) {
        *terms << QStringLiteral("a.feed_id = %1").arg(binds.add(filter.feedId));
    }
    if (filter.folderId != 0) {
        // A subquery of its own, because the scope may already own the statement's CTE.
        *terms << QStringLiteral("a.feed_id IN (SELECT id FROM feed WHERE folder_id IN "
                                 "(%1SELECT id FROM tree))")
                          .arg(folderTreeCte(binds.add(filter.folderId)));
    }
    if (filter.tagId != 0) {
        *terms << QStringLiteral("EXISTS (SELECT 1 FROM article_tag tf "
                                 "WHERE tf.article_id = a.id AND tf.tag_id = %1)")
                          .arg(binds.add(filter.tagId));
    }
    if (filter.publishedAfter != 0) {
        *terms << QStringLiteral("a.published_at >= %1").arg(binds.add(filter.publishedAfter));
    }
    if (filter.publishedBefore != 0) {
        *terms << QStringLiteral("a.published_at < %1").arg(binds.add(filter.publishedBefore));
    }
    if (!filter.excludedMatch.isEmpty()) {
        *terms << QStringLiteral("a.id NOT IN (SELECT rowid FROM article_fts "
                                 "WHERE article_fts MATCH %1)")
                          .arg(binds.add(filter.excludedMatch));
    }
    if (!filter.ids.isEmpty()) {
        *terms << QStringLiteral("a.id IN (%1)").arg(inList(filter.ids, binds));
    }
    if (!filter.hashes.isEmpty()) {
        *terms << QStringLiteral("a.hash IN (%1)").arg(inList(filter.hashes, binds));
    }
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

// Keyset predicate for the date order: strictly older, or the same second with a smaller id.
// Without a cursor the first page simply starts at the top of the index.
QString dateCursorTerm(const std::optional<KeysetCursor>& cursor, SortOrder sort, Binds& binds) {
    if (!cursor.has_value()) {
        return {};
    }
    const QString published = binds.add(cursor->publishedAt);
    const QString id = binds.add(cursor->id);
    if (sort == SortOrder::PublishedAsc) {
        return QStringLiteral("(a.published_at > %1 OR (a.published_at = %1 AND a.id > %2))")
                .arg(published, id);
    }
    return QStringLiteral("(a.published_at < %1 OR (a.published_at = %1 AND a.id < %2))")
            .arg(published, id);
}

QString dateOrder(SortOrder sort) {
    return sort == SortOrder::PublishedAsc
                   ? QStringLiteral("ORDER BY a.published_at ASC, a.id ASC")
                   : QStringLiteral("ORDER BY a.published_at DESC, a.id DESC");
}

// The scope part of a search: its CTE, if any, and its WHERE terms.
std::optional<StorageError> searchScope(const PageFilter& filter, Binds& binds, QString* cte,
                                        QStringList* terms) {
    if (!filter.within.has_value()) return std::nullopt;
    const ScopeBuild build = pageScopeClause(*filter.within, filter, binds);
    if (build.error.has_value()) return build.error;
    *cte = build.clause.cte;
    terms->append(build.clause.terms);
    return std::nullopt;
}

std::optional<StorageError> buildSearch(const ArticleQuery& query, const PageFilter& filter,
                                        PreparedQuery* out) {
    if (query.scope.searchQuery.trimmed().isEmpty()) {
        return queryError(QStringLiteral("build search query"),
                          QStringLiteral("Search scope needs an FTS5 MATCH expression"));
    }

    Binds binds;
    QString cte;
    QStringList terms;
    const QString matchPlaceholder = binds.add(query.scope.searchQuery);
    terms << QStringLiteral("article_fts MATCH %1").arg(matchPlaceholder);
    // Exclude hidden articles via the tiny partial idx_article_hidden index rather than reading
    // article overflow pages (is_hidden sits after content_html/content_text) on every FTS hit.
    terms << QStringLiteral("article_fts.rowid NOT IN (SELECT id FROM article "
                            "WHERE is_hidden = 1)");

    PageFilter remaining = filter;
    const bool unreadScope = filter.within.has_value()
                             && filter.within->kind == Scope::Kind::Unread;
    if (unreadScope) remaining.within.reset();
    const bool unreadFilter = filter.unreadOnly || unreadScope;
    if (unreadFilter) {
        // Unary '+' keeps SQLite from inverting the plan into INDEX 0:=M4 rowid probes.
        terms << QStringLiteral("+article_fts.rowid IN (SELECT id FROM article "
                                "WHERE is_read = 0 AND is_hidden = 0)");
        remaining.unreadOnly = false;
    }

    if (auto failure = searchScope(remaining, binds, &cte, &terms)) {
        return failure;
    }
    appendFilters(query.scope, remaining, binds, &terms);

    const bool needsArticleInHits =
            query.sort != SortOrder::RelevanceAsc || remaining.within.has_value()
            || remaining.readOnly || remaining.notedOnly || remaining.feedId != 0
            || remaining.folderId != 0 || remaining.tagId != 0 || remaining.publishedAfter != 0
            || remaining.publishedBefore != 0 || !remaining.excludedMatch.isEmpty()
            || !remaining.ids.isEmpty() || !remaining.hashes.isEmpty() || remaining.starredOnly;
    const QString rowIdExpr = needsArticleInHits ? QStringLiteral("a.id")
                                                 : QStringLiteral("article_fts.rowid");

    const bool ranked = query.sort == SortOrder::RelevanceAsc;
    const QString joinArticle =
            needsArticleInHits ? QStringLiteral("  JOIN article a ON a.id = article_fts.rowid\n")
                               : QString();
    QString order;
    QString outerOrder;
    QString after;
    if (ranked) {
        order = QStringLiteral("ORDER BY rank ASC, id DESC");
        outerOrder = QStringLiteral("ORDER BY hits.rank ASC, hits.id DESC");
        if (query.cursor.has_value()) {
            // Relevance paging resumes after the last row's rank, with the id breaking exact ties.
            const QString rank = binds.add(query.cursor->rank);
            const QString id = binds.add(query.cursor->id);
            after = QStringLiteral("  WHERE (rank > %1 OR (rank = %1 AND id < %2))\n")
                            .arg(rank, id);
        }
    } else {
        const QString cursorTerm = dateCursorTerm(query.cursor, query.sort, binds);
        if (!cursorTerm.isEmpty()) {
            terms << cursorTerm;
        }
        order = dateOrder(query.sort);
        outerOrder = order;
    }

    const QString limit = binds.add(query.limit);
    const QString matched = QStringLiteral("  SELECT article_fts.rowid AS id, %1 AS rank\n"
                                           "  FROM article_fts\n"
                                           "%2"
                                           "  WHERE %3\n")
                                    .arg(kRankExpression, joinArticle,
                                         terms.join(QStringLiteral("\n    AND ")));
    // Select the top LIMIT rows before computing snippet(): otherwise SQLite evaluates snippet()
    // on every matching FTS5 row (hundreds of thousands on broad queries) before sorting.
    //
    // By relevance, the newest kRankedMatches are ranked in one walk of the index, newest first,
    // and the cursor narrows that set afterwards so that every page ranks the same one.
    const QString hitsCte =
            ranked ? QStringLiteral("newest AS MATERIALIZED (\n"
                                    "%1"
                                    "  ORDER BY article_fts.rowid DESC\n"
                                    "  LIMIT %2\n"
                                    "),\n"
                                    "hits AS (\n"
                                    "  SELECT id, rank FROM newest\n"
                                    "%3"
                                    "  %4\n"
                                    "  LIMIT %5\n"
                                    ")\n")
                             .arg(matched)
                             .arg(kRankedMatches)
                             .arg(after, order, limit)
                   : QStringLiteral("hits AS (\n%1  %2\n  LIMIT %3\n)\n")
                             .arg(matched, order, limit);
    const QString withClause = cte.isEmpty() ? QStringLiteral("WITH ") + hitsCte
                                             : cte.trimmed() + QStringLiteral(",\n") + hitsCte;
    // Matches are marked with U+0002 and U+0003, which the reader of the rows turns into <b>
    // after escaping the text, so that nothing in an article can pass for a mark.
    const QString deferredSnippet =
            QStringLiteral("(SELECT snippet(article_fts, 1, char(2), char(3), '…', 20) "
                           "FROM article_fts WHERE article_fts.rowid = hits.id "
                           "AND article_fts MATCH %1) AS snippet")
                    .arg(matchPlaceholder);
    const QString cols = pageColumns() + QStringLiteral(", ") + deferredSnippet
                         + QStringLiteral(", hits.rank AS rank");
    out->sql = withClause
               + QStringLiteral("SELECT %1\n"
                                "FROM hits\n"
                                "JOIN article a ON a.id = hits.id\n"
                                "JOIN feed f ON f.id = a.feed_id\n"
                                "%2")
                         .arg(cols, outerOrder);
    out->binds = binds.values();
    return std::nullopt;
}

// Mark-read accepts the views that have a row predicate. Search and Digest do not: a search
// result set is marked row by row, and Digest is not a stored view.
std::optional<StorageError> markReadScope(const Scope& scope, const PageFilter& filter,
                                          Binds& binds, QString* cte, QStringList* terms) {
    switch (scope.kind) {
        case Scope::Kind::All:
        case Scope::Kind::Unread:
            return std::nullopt;
        case Scope::Kind::Starred:
            // The Starred view marks only the rows it shows. Without this term the UPDATE would hit
            // every unread row in the database.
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
        case VerifiedQuery::GlobalPageAscending:
            return QStringLiteral("global_page_ascending");
        case VerifiedQuery::DuplicateLookup:
            return QStringLiteral("duplicate_lookup");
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
    if (auto failure = checkRowLists(filter)) {
        return failure;
    }
    if (query.collapseDuplicates) {
        // ArticleRepository::page groups the rows of several statements. One that ignored the flag
        // would silently show duplicates, so fail.
        return queryError(QStringLiteral("build page query"),
                          QStringLiteral("collapseDuplicates is applied by the repository, "
                                         "not by a page query"));
    }
    if (query.scope.kind == Scope::Kind::Search) {
        return buildSearch(query, filter, out);
    }
    if (query.scope.kind == Scope::Kind::Digest) {
        return queryError(QStringLiteral("build page query"),
                          QStringLiteral("Digest is not a stored page; phase 6 assembles it"));
    }
    if (query.sort == SortOrder::RelevanceAsc) {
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
    appendFilters(query.scope, filter, binds, &terms);
    const QString cursorTerm = dateCursorTerm(query.cursor, query.sort, binds);
    if (!cursorTerm.isEmpty()) {
        terms << cursorTerm;
    }

    // A row list is a handful of lookups. The scope's INDEXED BY would walk the whole index, and
    // left to itself the planner picks a feed's own index for the copies of a few stories.
    QString from = scope.clause.from;
    if (!filter.ids.isEmpty()) {
        from = QStringLiteral("FROM article a");
    } else if (!filter.hashes.isEmpty()) {
        from = QStringLiteral("FROM article a INDEXED BY idx_article_hash_time");
    }

    const QString limit = binds.add(query.limit);
    out->sql = QStringLiteral("%1SELECT %2\n"
                              "%3\n"
                              "JOIN feed f ON f.id = a.feed_id\n"
                              "WHERE %4\n"
                              "%5\n"
                              "LIMIT %6")
                       .arg(scope.clause.cte, pageColumns(), from,
                            terms.join(QStringLiteral("\n  AND ")), dateOrder(query.sort), limit);
    out->binds = binds.values();
    return std::nullopt;
}

QString literalTermSql(const QString& placeholder) {
    return QStringLiteral(
               "instr(lower(coalesce(a.title, '') || ' ' || coalesce(a.content_text, '') || ' ' "
               "|| coalesce(a.author, '') || ' ' || coalesce(a.note, '')), lower(%1)) > 0")
        .arg(placeholder);
}

std::optional<StorageError> buildCountQuery(const Scope& scope, const PageFilter& filter,
                                            PreparedQuery* out) {
    if (auto failure = checkRowLists(filter)) {
        return failure;
    }
    Binds binds;
    QString cte;
    QString from = QStringLiteral("FROM article a");
    QStringList terms;
    terms << QStringLiteral("a.is_hidden = 0");
    if (scope.kind == Scope::Kind::Search) {
        if (scope.searchQuery.trimmed().isEmpty()) {
            return queryError(QStringLiteral("build count query"),
                              QStringLiteral("Search scope needs an FTS5 MATCH expression"));
        }
        from = QStringLiteral("FROM article_fts JOIN article a ON a.id = article_fts.rowid");
        terms << QStringLiteral("article_fts MATCH %1").arg(binds.add(scope.searchQuery));
        if (auto failure = searchScope(filter, binds, &cte, &terms)) {
            return failure;
        }
    } else {
        // No INDEXED BY here: a count needs no order, so the planner is free to choose.
        const ScopeBuild build = pageScopeClause(scope, filter, binds);
        if (build.error.has_value()) {
            return build.error;
        }
        cte = build.clause.cte;
        terms.append(build.clause.terms);
    }
    appendFilters(scope, filter, binds, &terms);
    out->sql = QStringLiteral("%1SELECT COUNT(*)\n%2\nJOIN feed f ON f.id = a.feed_id\nWHERE %3")
                       .arg(cte, from, terms.join(QStringLiteral("\n  AND ")));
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
        case VerifiedQuery::GlobalPageAscending:
            page.sort = SortOrder::PublishedAsc;
            return buildPageQuery(page, noFilter, out);
        case VerifiedQuery::DuplicateLookup: {
            PageFilter sameHash;
            sameHash.hashes = QStringList{QStringLiteral("a"), QStringLiteral("b")};
            page.cursor.reset();
            return buildPageQuery(page, sameHash, out);
        }
        case VerifiedQuery::Count:
            break;
    }
    return queryError(QStringLiteral("build verified query"),
                      QStringLiteral("unknown verified query"));
}

}  // namespace tide::storage
