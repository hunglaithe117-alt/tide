#include "storage/repositories/search_index.h"

#include "storage/repositories/statement.h"

namespace tide::storage {

std::optional<StorageError> rebuildSearchIndex(Database& db) {
    Statement statement(db, "INSERT INTO article_fts (article_fts) VALUES ('rebuild')",
                        "search index rebuild");
    if (auto failure = statement.failure()) return failure;
    bool row = false;
    return statement.step(&row);
}

}  // namespace tide::storage
