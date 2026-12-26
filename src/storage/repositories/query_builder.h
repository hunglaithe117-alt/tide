// ArticleQuery -> SQL, the only place a page's shape is decided.
//
// Nothing user-supplied is ever interpolated: filter values and the MATCH expression are binds,
// and the only text formatted into the statement is a fragment selected by a closed enum — an
// index name, a scope's WHERE shape, an ORDER BY. That is what keeps `INDEXED BY` provably
// reachable and the plan test meaningful.
//
// The builder is pure: it takes values and returns {sql, binds}. ArticleRepository executes the
// result, and the EXPLAIN golden test builds the same pair, so a plan that is pinned is the plan
// production runs.
#pragma once

#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>

#include <optional>

#include "core/types.h"
#include "storage/database.h"
#include "storage/repositories/prepared_query.h"

namespace tide::storage {

// One page. The virtualized list asks for one screen plus a page ahead, never more than
// this; the limit itself is a bind.
inline constexpr int kMaxPageLimit = 500;
inline constexpr int kDefaultPageLimit = 200;

// Sorting by relevance costs the same for every match, so a word found in most of a large library
// cannot be ranked in time. Relevance is therefore judged among the newest this many posts that
// match and pass the filters. A search with fewer matches is not affected, and sorting by date is
// never cut short.
inline constexpr int kRankedMatches = 5000;

// The condition "article `a` holds the bound word as written", ignoring ASCII case.
QString literalTermSql(const QString& placeholder);

// Predicates a view applies on top of its scope. ArticleQuery carries exactly one Scope, but
// views such as Folder×Unread and Feed×Starred are a scope plus one flag, so the combination
// is expressed here instead of widening the contract type.
struct PageFilter {
    bool unreadOnly = false;
    bool starredOnly = false;
    // Scope::Today only: local midnight as epoch seconds. A Today query without it would silently
    // mean "all", so the builder rejects the request instead.
    qint64 todayStart = 0;

    // What a typed search adds. Zero and empty mean "no restriction".
    bool readOnly = false;
    bool notedOnly = false;
    qint64 feedId = 0;
    qint64 folderId = 0;  // Includes its subfolders.
    qint64 tagId = 0;
    qint64 publishedAfter = 0;   // Inclusive.
    qint64 publishedBefore = 0;  // Exclusive.
    QString excludedMatch;       // FTS5 expression whose matches are left out.
    QStringList literals;        // core::SearchQuery::literalTerms.
    std::optional<Scope> within;  // Scope::Search only: the view the search runs in.

    // Restricts the page to these rows, to patch a list that is already loaded. At most
    // kMaxPageLimit values each.
    QVector<qint64> ids;
    QStringList hashes;

    bool operator==(const PageFilter& other) const {
        const bool sameScope = within.has_value() == other.within.has_value()
            && (!within || (within->kind == other.within->kind && within->id == other.within->id
                            && within->recursive == other.within->recursive
                            && within->searchQuery == other.within->searchQuery));
        return sameScope && unreadOnly == other.unreadOnly && starredOnly == other.starredOnly
            && todayStart == other.todayStart && readOnly == other.readOnly
            && notedOnly == other.notedOnly && feedId == other.feedId
            && folderId == other.folderId && tagId == other.tagId
            && publishedAfter == other.publishedAfter
            && publishedBefore == other.publishedBefore && excludedMatch == other.excludedMatch
            && literals == other.literals && ids == other.ids && hashes == other.hashes;
    }
    bool operator!=(const PageFilter& other) const { return !(*this == other); }
};

// ArticleListItem column order shared by the date page and the search projection, so the row
// reader in ArticleRepository has exactly one shape to know.
enum ArticleListColumn : int {
    ListId = 0,
    ListFeedId,
    ListFeedTitle,
    ListTitle,
    ListExcerpt,
    ListAuthor,
    ListHash,
    ListPublishedAt,
    ListIsRead,
    ListIsStarred,
    ListHasNote,
    ListHasEnclosure,
    ListHasTags,
    ListSnippet,  // Search only.
    ListRank,     // Search only.
    ListColumnCount,
};

// The named queries whose plans the EXPLAIN test pins. The set is closed on purpose: a new
// query gets a name and a golden plan, not a substring match.
enum class VerifiedQuery : int {
    GlobalPage = 0,
    GlobalFirstPage,   // No cursor: the plan opens with a SCAN of the ordered index instead.
    FeedPage,
    FolderPage,        // Recursive, hence the CTE.
    FolderUnreadPage,  // Folder view with the unread toggle.
    TagPage,
    UnreadPage,
    StarredPage,
    FeedStarredPage,  // Feed view with the starred toggle.
    UnreadCounts,
    SearchRelevance,
    SearchDate,
    MarkReadAll,
    MarkReadFeed,
    GlobalPageAscending,
    DuplicateLookup,  // Rows sharing a hash, for grouping.
    Count,
};

QString verifiedQueryName(VerifiedQuery query);

// Builds `query` with representative binds (no execution, no rows needed: EXPLAIN QUERY PLAN
// compiles the statement, it does not run it).
std::optional<StorageError> buildVerifiedQuery(VerifiedQuery query, PreparedQuery* out);

// The page query for `query`. Fails for a scope that is not a page (Digest), for an empty search
// expression, for a Today request without todayStart, and for collapseDuplicates, which no single
// statement expresses: ArticleRepository::page groups the rows.
std::optional<StorageError> buildPageQuery(const ArticleQuery& query, const PageFilter& filter,
                                           PreparedQuery* out);

// COUNT(*) of the rows the same page query would list.
std::optional<StorageError> buildCountQuery(const Scope& scope, const PageFilter& filter,
                                            PreparedQuery* out);

// Unread counts per feed.
PreparedQuery buildUnreadCountsQuery();

// One UPDATE ... RETURNING id statement; the scope selects the view being marked read and
// `filter.todayStart` supplies the Today bound. `readAt` is the stamp stored in read_at.
std::optional<StorageError> buildMarkReadQuery(const Scope& scope, qint64 readAt,
                                               const PageFilter& filter, PreparedQuery* out);

// Undo in blocks of 500 ids; `ids` holds the values of the IN list.
inline constexpr int kUndoChunkSize = 500;

}  // namespace tide::storage
