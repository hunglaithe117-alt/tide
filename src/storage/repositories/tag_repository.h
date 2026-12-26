// The `tag` and `article_tag` tables.
//
// Tag names are COLLATE NOCASE UNIQUE, so a case-only rename collides in the database rather
// than here; the repository reports the constraint instead of normalising on the client.
#pragma once

#include <QVector>

#include <optional>

#include "core/types.h"
#include "storage/database.h"

namespace tide::storage {

class TagRepository {
public:
    explicit TagRepository(Database& db);

    std::optional<StorageError> insert(const QString& name, const QString& color, qint64* id);

    std::optional<StorageError> byName(const QString& name, tide::Tag* out, bool* found);

    std::optional<StorageError> rename(qint64 tagId, const QString& name);
    std::optional<StorageError> setColor(qint64 tagId, const QString& color);

    // article_tag rows cascade with the tag (ON DELETE CASCADE).
    std::optional<StorageError> remove(qint64 tagId);

    // Alphabetical, which is the sidebar order for the tag list.
    std::optional<StorageError> list(QVector<tide::Tag>* out);

    // The articles that carry the tag.
    std::optional<StorageError> articleIds(qint64 tagId, QVector<qint64>* out);

    std::optional<StorageError> tagsForArticle(qint64 articleId, QVector<tide::Tag>* out);

    // Tagging twice is the same state, not an error. The pair is the primary key, so only a
    // duplicate is ignored.
    std::optional<StorageError> attach(qint64 articleId, qint64 tagId);

    std::optional<StorageError> detach(qint64 articleId, qint64 tagId);

private:
    Database& db_;
};

}  // namespace tide::storage
