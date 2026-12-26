// The `saved_search` table.
//
// core/types.h has no SavedSearch because nothing above storage names it yet; the row shape
// lives here until it earns a core type.
#pragma once

#include <QPair>
#include <QString>
#include <QVector>

#include <optional>

#include "core/search_query.h"
#include "storage/database.h"

namespace tide::storage {

struct SavedSearch {
    qint64 id = 0;
    QString name;
    QString query;
    int position = 0;
    qint64 createdAt = 0;
    bool notify = false;  // Alert when a new article matches.
};

// Resolves feed:, folder: and tag: names against the database, ignoring case. A complete name wins
// over a partial one. Loaded once; use it on the storage thread and discard it.
class DatabaseNameResolver final : public core::ISearchNameResolver {
public:
    std::optional<StorageError> load(Database& db);

    QVector<qint64> feedIds(const QString& name) const override;
    QVector<qint64> folderIds(const QString& name) const override;
    QVector<qint64> tagIds(const QString& name) const override;

private:
    using Names = QVector<QPair<QString, qint64>>;
    static QVector<qint64> lookUp(const Names& names, const QString& wanted);

    Names feeds_;
    Names folders_;
    Names tags_;
};

class SavedSearchRepository {
public:
    explicit SavedSearchRepository(Database& db);

    std::optional<StorageError> insert(const SavedSearch& search, qint64* id);

    // name, query and notify: position is changed by reorder(), created_at never changes.
    std::optional<StorageError> update(const SavedSearch& search);

    // The name only, so a rename cannot undo an edit of the query made meanwhile.
    std::optional<StorageError> rename(qint64 id, const QString& name);

    std::optional<StorageError> reorder(qint64 id, int position);

    std::optional<StorageError> remove(qint64 id);

    // Sidebar order: position, then name.
    std::optional<StorageError> list(QVector<SavedSearch>* out);

    std::optional<StorageError> get(qint64 id, SavedSearch* out, bool* found);

    // The visible articles `query` finds, newest first, at most `limit`. With `among`, only those
    // articles are considered. A query that is empty or names something unknown or ambiguous finds
    // nothing: running it without that filter would match far too much.
    std::optional<StorageError> matchingArticles(const core::SearchQuery& query,
                                                 const std::optional<QVector<qint64>>& among,
                                                 int limit, QVector<qint64>* ids);

private:
    Database& db_;
};

}  // namespace tide::storage
