// The `saved_search` table (02 §1, 05 §2).
//
// core/types.h has no SavedSearch because nothing above storage names it until the sidebar lands
// in phase 4; the row shape lives here until it earns a core type.
#pragma once

#include <QString>
#include <QVector>

#include <optional>

#include "storage/database.h"

namespace tide::storage {

struct SavedSearch {
    qint64 id = 0;
    QString name;
    QString query;
    int position = 0;
    qint64 createdAt = 0;
};

class SavedSearchRepository {
public:
    explicit SavedSearchRepository(Database& db);

    std::optional<StorageError> insert(const SavedSearch& search, qint64* id);

    // name and query only: position is changed by reorder(), created_at never changes.
    std::optional<StorageError> update(const SavedSearch& search);

    std::optional<StorageError> reorder(qint64 id, int position);

    std::optional<StorageError> remove(qint64 id);

    // Sidebar order: position, then name.
    std::optional<StorageError> list(QVector<SavedSearch>* out);

private:
    Database& db_;
};

}  // namespace tide::storage
