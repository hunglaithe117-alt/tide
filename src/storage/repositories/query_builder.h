// ArticleQuery -> SQL, the only place a page's shape is decided (02 §5.1, §5.3).
//
// Nothing user-supplied is ever interpolated: filter values and the MATCH expression are binds,
// and the only text formatted into the statement is a fragment selected by a closed enum — an
// index name, a scope's WHERE shape, an ORDER BY. That is what keeps `INDEXED BY` provably
// reachable and the plan test meaningful.
//
// The builder is pure: it takes values and returns {sql, binds}. ArticleRepository executes the
// result, and the EXPLAIN golden test builds the same pair, so a plan that is pinned is the plan
// production runs (T1.5 correction 1).
#pragma once

#include <QString>
#include <QVariant>
#include <QVector>

#include <optional>

#include "core/types.h"
#include "storage/database.h"
#include "storage/repositories/prepared_query.h"

namespace tide::storage {

// 02 §5.1 — one page. The virtualized list asks for one screen plus a page ahead, never more
// than this; the limit itself is a bind.
inline constexpr int kMaxPageLimit = 500;
inline constexpr int kDefaultPageLimit = 200;

// Predicates a view applies on top of its scope. ArticleQuery (core, frozen) carries exactly one
// Scope, but phase 4 renders Folder×Unread and Feed×Starred — a scope plus one flag — so the
// combination is expressed here instead of widening the contract type.
struct PageFilter {
    bool unreadOnly = false;
    bool starredOnly = false;
    // Scope::Today only: local midnight as epoch seconds. A Today query without it would silently
    // mean "all", so the builder rejects the request instead.
    qint64 todayStart = 0;

    bool operator==(const PageFilter& other) const {
        return unreadOnly == other.unreadOnly && starredOnly == other.starredOnly &&
               todayStart == other.todayStart;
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

// 02 §5 — the named queries whose plans the EXPLAIN test pins (T1.5 correction 1). The set is
// closed on purpose: a new query gets a name and a golden plan, not a substring match.
enum class VerifiedQuery : int {
    GlobalPage = 0,
    GlobalFirstPage,   // No cursor: the plan opens with a SCAN of the ordered index instead.
    FeedPage,
    FolderPage,        // Recursive, hence the CTE.
    FolderUnreadPage,  // Phase 4's folder view with the unread toggle.
    TagPage,
    UnreadPage,
    StarredPage,
    FeedStarredPage,  // Phase 4's feed view with the starred toggle.
    UnreadCounts,
    SearchRelevance,
    SearchDate,
    MarkReadAll,
    MarkReadFeed,
    Count,
};

QString verifiedQueryName(VerifiedQuery query);

// Builds `query` with representative binds (no execution, no rows needed: EXPLAIN QUERY PLAN
// compiles the statement, it does not run it).
std::optional<StorageError> buildVerifiedQuery(VerifiedQuery query, PreparedQuery* out);

// The page query for `query`. Fails for a scope that is not a page (Digest), for an empty search
// expression, and for a Today request without todayStart.
std::optional<StorageError> buildPageQuery(const ArticleQuery& query, const PageFilter& filter,
                                           PreparedQuery* out);

// 02 §5.2 — unread counts per feed.
PreparedQuery buildUnreadCountsQuery();

// 02 §5.5 — one UPDATE ... RETURNING id statement; the scope selects the view being marked read
// and `filter.todayStart` supplies the Today bound. `readAt` is the stamp stored in read_at.
std::optional<StorageError> buildMarkReadQuery(const Scope& scope, qint64 readAt,
                                               const PageFilter& filter, PreparedQuery* out);

// 02 §5.5 — undo in blocks of 500 ids; `ids` holds the values of the IN list.
inline constexpr int kUndoChunkSize = 500;

}  // namespace tide::storage
