#include "storage/repositories/tag_repository.h"

#include "storage/repositories/statement.h"

namespace tide::storage {
namespace {

std::optional<StorageError> bindOptionalText(Statement& statement, int index,
                                            const QString& value) {
    if (value.isEmpty()) {
        return statement.bindNull(index);
    }
    return statement.bind(index, value);
}

}  // namespace

TagRepository::TagRepository(Database& db) : db_(db) {}

std::optional<StorageError> TagRepository::insert(const QString& name, const QString& color,
                                                  qint64* id) {
    Statement statement(db_, "INSERT INTO tag (name, color) VALUES (?1, ?2)", "tag insert");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, name)) {
        return failure;
    }
    if (auto failure = bindOptionalText(statement, 2, color)) {
        return failure;
    }
    bool row = false;
    if (auto failure = statement.step(&row)) {
        return failure;
    }
    *id = lastInsertRowId(db_);
    return std::nullopt;
}

std::optional<StorageError> TagRepository::byName(const QString& name, tide::Tag* out,
                                                  bool* found) {
    Statement statement(db_, "SELECT id, name, color FROM tag WHERE name = ?1", "tag by name");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, name)) {
        return failure;
    }
    bool row = false;
    if (auto failure = statement.step(&row)) {
        return failure;
    }
    *found = row;
    if (row) {
        out->id = statement.integer64(0);
        out->name = statement.text(1);
        out->color = statement.text(2);
    }
    return std::nullopt;
}

std::optional<StorageError> TagRepository::rename(qint64 tagId, const QString& name) {
    Statement statement(db_, "UPDATE tag SET name = ?1 WHERE id = ?2", "tag rename");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, name)) {
        return failure;
    }
    if (auto failure = statement.bind(2, tagId)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> TagRepository::setColor(qint64 tagId, const QString& color) {
    Statement statement(db_, "UPDATE tag SET color = ?1 WHERE id = ?2", "tag color");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = bindOptionalText(statement, 1, color)) {
        return failure;
    }
    if (auto failure = statement.bind(2, tagId)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> TagRepository::remove(qint64 tagId) {
    Statement statement(db_, "DELETE FROM tag WHERE id = ?1", "tag delete");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, tagId)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> TagRepository::list(QVector<tide::Tag>* out) {
    Statement statement(db_, "SELECT id, name, color FROM tag ORDER BY name COLLATE NOCASE, id",
                        "tag list");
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
        tide::Tag tag;
        tag.id = statement.integer64(0);
        tag.name = statement.text(1);
        tag.color = statement.text(2);
        out->append(tag);
    }
    return std::nullopt;
}

std::optional<StorageError> TagRepository::articleIds(qint64 tagId, QVector<qint64>* out) {
    Statement statement(db_, "SELECT article_id FROM article_tag WHERE tag_id = ?1",
                        "tag articles");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, tagId)) {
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
        out->append(statement.integer64(0));
    }
    return std::nullopt;
}

std::optional<StorageError> TagRepository::tagsForArticle(qint64 articleId,
                                                          QVector<tide::Tag>* out) {
    Statement statement(db_,
                        "SELECT t.id, t.name, t.color FROM article_tag atg "
                        "JOIN tag t ON t.id = atg.tag_id WHERE atg.article_id = ?1 "
                        "ORDER BY t.name COLLATE NOCASE, t.id",
                        "tag for article");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, articleId)) {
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
        tide::Tag tag;
        tag.id = statement.integer64(0);
        tag.name = statement.text(1);
        tag.color = statement.text(2);
        out->append(tag);
    }
    return std::nullopt;
}

std::optional<StorageError> TagRepository::attach(qint64 articleId, qint64 tagId) {
    // ON CONFLICT DO NOTHING keeps a repeat attach idempotent while leaving other constraint
    // violations — a missing article or tag id, enforced by the foreign keys — to surface as an
    // error instead of being hidden behind a blanket IGNORE.
    Statement statement(db_,
                        "INSERT INTO article_tag (article_id, tag_id) VALUES (?1, ?2) "
                        "ON CONFLICT DO NOTHING",
                        "tag attach");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, articleId)) {
        return failure;
    }
    if (auto failure = statement.bind(2, tagId)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> TagRepository::detach(qint64 articleId, qint64 tagId) {
    Statement statement(db_, "DELETE FROM article_tag WHERE article_id = ?1 AND tag_id = ?2",
                        "tag detach");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, articleId)) {
        return failure;
    }
    if (auto failure = statement.bind(2, tagId)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

}  // namespace tide::storage
