// tide_rank(): the order of FTS5's bm25(), without its corpus-wide count when the search is a single
// term or phrase.
#pragma once

struct sqlite3;

namespace tide::storage {

// Used as tide_rank(article_fts, weight...) in a query on an FTS5 table. A lower value is a better
// match, as with bm25(). With two or more phrases the value is bm25()'s own. With one, its rarity
// weight is the same for every row and cannot change their order, so it is taken as 1 and the
// matches are never counted: over a large library that count costs as much as the search.
bool registerSearchRank(sqlite3* db);

}  // namespace tide::storage
