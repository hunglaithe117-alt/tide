#include "storage/repositories/saved_search_repository.h"

#include "storage/repositories/statement.h"

namespace tide::storage {

SavedSearchRepository::SavedSearchRepository(Database& db) : db_(db) {}

std::optional<StorageError> SavedSearchRepository::insert(const SavedSearch& search, qint64* id) {
    Statement statement(db_,
                        "INSERT INTO saved_search (name, query, position, created_at) "
                        "VALUES (?1, ?2, ?3, ?4)",
                        "saved_search insert");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, search.name)) {
        return failure;
    }
    if (auto failure = statement.bind(2, search.query)) {
        return failure;
    }
    if (auto failure = statement.bind(3, search.position)) {
        return failure;
    }
    if (auto failure = statement.bind(4, search.createdAt)) {
        return failure;
    }
    bool row = false;
    if (auto failure = statement.step(&row)) {
        return failure;
    }
    *id = lastInsertRowId(db_);
    return std::nullopt;
}

std::optional<StorageError> SavedSearchRepository::update(const SavedSearch& search) {
    Statement statement(db_, "UPDATE saved_search SET name = ?1, query = ?2 WHERE id = ?3",
                        "saved_search update");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, search.name)) {
        return failure;
    }
    if (auto failure = statement.bind(2, search.query)) {
        return failure;
    }
    if (auto failure = statement.bind(3, search.id)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> SavedSearchRepository::reorder(qint64 id, int position) {
    Statement statement(db_, "UPDATE saved_search SET position = ?1 WHERE id = ?2",
                        "saved_search reorder");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, position)) {
        return failure;
    }
    if (auto failure = statement.bind(2, id)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> SavedSearchRepository::remove(qint64 id) {
    Statement statement(db_, "DELETE FROM saved_search WHERE id = ?1", "saved_search delete");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, id)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> SavedSearchRepository::list(QVector<SavedSearch>* out) {
    Statement statement(db_,
                        "SELECT id, name, query, position, created_at FROM saved_search "
                        "ORDER BY position, name COLLATE NOCASE, id",
                        "saved_search list");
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
        SavedSearch search;
        search.id = statement.integer64(0);
        search.name = statement.text(1);
        search.query = statement.text(2);
        search.position = statement.integer(3);
        search.createdAt = statement.integer64(4);
        out->append(search);
    }
    return std::nullopt;
}

}  // namespace tide::storage
