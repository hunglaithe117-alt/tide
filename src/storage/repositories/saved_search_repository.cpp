#include "storage/repositories/query_builder.h"
#include "storage/repositories/saved_search_repository.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QStringList>

#include <algorithm>

#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/statement.h"
#include "storage/repositories/tag_repository.h"

namespace tide::storage {
namespace {

QString jsonIds(const QVector<qint64>& ids) {
    QJsonArray array;
    for (const qint64 id : ids) array.append(id);
    return QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
}

SavedSearch readRow(const Statement& statement) {
    SavedSearch search;
    search.id = statement.integer64(0);
    search.name = statement.text(1);
    search.query = statement.text(2);
    search.position = statement.integer(3);
    search.createdAt = statement.integer64(4);
    search.notify = statement.boolean(5);
    return search;
}

}  // namespace

std::optional<StorageError> DatabaseNameResolver::load(Database& db) {
    QVector<Feed> feeds;
    if (auto failure = FeedRepository(db).list(&feeds)) return failure;
    for (const Feed& feed : feeds) feeds_.append({feed.displayTitle(), feed.id});
    QVector<Folder> folders;
    if (auto failure = FolderRepository(db).list(&folders)) return failure;
    for (const Folder& folder : folders) folders_.append({folder.name, folder.id});
    QVector<Tag> tags;
    if (auto failure = TagRepository(db).list(&tags)) return failure;
    for (const Tag& tag : tags) tags_.append({tag.name, tag.id});
    return std::nullopt;
}

QVector<qint64> DatabaseNameResolver::feedIds(const QString& name) const {
    return lookUp(feeds_, name);
}

QVector<qint64> DatabaseNameResolver::folderIds(const QString& name) const {
    return lookUp(folders_, name);
}

QVector<qint64> DatabaseNameResolver::tagIds(const QString& name) const {
    return lookUp(tags_, name);
}

QVector<qint64> DatabaseNameResolver::lookUp(const Names& names, const QString& wanted) {
    QVector<qint64> exact;
    QVector<qint64> partial;
    for (const auto& [name, id] : names) {
        if (name.compare(wanted, Qt::CaseInsensitive) == 0) {
            exact.append(id);
        } else if (name.contains(wanted, Qt::CaseInsensitive)) {
            partial.append(id);
        }
    }
    return exact.isEmpty() ? partial : exact;
}

SavedSearchRepository::SavedSearchRepository(Database& db) : db_(db) {}

std::optional<StorageError> SavedSearchRepository::insert(const SavedSearch& search, qint64* id) {
    Statement statement(db_,
                        "INSERT INTO saved_search (name, query, position, created_at, notify) "
                        "VALUES (?1, ?2, ?3, ?4, ?5)",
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
    if (auto failure = statement.bind(5, search.notify)) {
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
    Statement statement(db_, "UPDATE saved_search SET name = ?1, query = ?2, notify = ?4 WHERE id = ?3",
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
    if (auto failure = statement.bind(4, search.notify)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> SavedSearchRepository::rename(qint64 id, const QString& name) {
    Statement statement(db_, "UPDATE saved_search SET name = ?1 WHERE id = ?2",
                        "saved_search rename");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, name)) return failure;
    if (auto failure = statement.bind(2, id)) return failure;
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
                        "SELECT id, name, query, position, created_at, notify FROM saved_search "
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
        out->append(readRow(statement));
    }
    return std::nullopt;
}

std::optional<StorageError> SavedSearchRepository::get(qint64 id, SavedSearch* out, bool* found) {
    Statement statement(db_,
                        "SELECT id, name, query, position, created_at, notify FROM saved_search "
                        "WHERE id = ?1",
                        "saved_search get");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, id)) return failure;
    if (auto failure = statement.step(found)) return failure;
    if (*found) *out = readRow(statement);
    return std::nullopt;
}

std::optional<StorageError> SavedSearchRepository::matchingArticles(
    const core::SearchQuery& query, const std::optional<QVector<qint64>>& among, int limit,
    QVector<qint64>* ids) {
    if (query.isEmpty() || !query.ambiguous.isEmpty() || !query.unresolved.isEmpty() ||
        (among && among->isEmpty())) {
        return std::nullopt;
    }

    QVector<QVariant> binds;
    const auto bind = [&binds](const QVariant& value) {
        binds.append(value);
        return QStringLiteral("?%1").arg(binds.size());
    };
    const bool match = !query.matchExpression.isEmpty();
    QStringList terms{QStringLiteral("a.is_hidden = 0")};
    if (match) terms << QStringLiteral("article_fts MATCH %1").arg(bind(query.matchExpression));
    for (const QString& literal : query.literalTerms) terms << literalTermSql(bind(literal));
    if (!query.excludedTerms.isEmpty()) {
        terms << QStringLiteral(
                     "a.id NOT IN (SELECT rowid FROM article_fts WHERE article_fts MATCH %1)")
                     .arg(bind(query.excludedMatch()));
    }
    if (among) {
        // New ids are close together, so the range keeps FTS5 from walking a common word's whole
        // history.
        const auto [low, high] = std::minmax_element(among->cbegin(), among->cend());
        terms << QStringLiteral("%1 BETWEEN %2 AND %3")
                     .arg(match ? QStringLiteral("article_fts.rowid") : QStringLiteral("a.id"),
                          bind(*low), bind(*high));
        terms << QStringLiteral("a.id IN (SELECT value FROM json_each(%1))")
                     .arg(bind(jsonIds(*among)));
    }

    const core::SearchFilters& filters = query.filters;
    if (filters.feedId) terms << QStringLiteral("a.feed_id = %1").arg(bind(*filters.feedId));
    if (filters.folderId) {
        QVector<qint64> folders;
        if (auto failure = FolderRepository(db_).descendantIds(*filters.folderId, true, &folders)) {
            return failure;
        }
        terms << QStringLiteral(
                     "a.feed_id IN (SELECT id FROM feed WHERE folder_id IN "
                     "(SELECT value FROM json_each(%1)))")
                     .arg(bind(jsonIds(folders)));
    }
    if (filters.tagId) {
        terms << QStringLiteral(
                     "EXISTS (SELECT 1 FROM article_tag t "
                     "WHERE t.article_id = a.id AND t.tag_id = %1)")
                     .arg(bind(*filters.tagId));
    }
    if (filters.isUnread) {
        terms << (*filters.isUnread ? QStringLiteral("a.is_read = 0")
                                    : QStringLiteral("a.is_read = 1"));
    }
    if (filters.isStarred) {
        terms << (*filters.isStarred ? QStringLiteral("a.is_starred = 1")
                                     : QStringLiteral("a.is_starred = 0"));
    }
    if (filters.hasNote) {
        terms << (*filters.hasNote ? QStringLiteral("COALESCE(a.note, '') <> ''")
                                   : QStringLiteral("COALESCE(a.note, '') = ''"));
    }
    if (filters.after) terms << QStringLiteral("a.published_at >= %1").arg(bind(*filters.after));
    if (filters.before) terms << QStringLiteral("a.published_at < %1").arg(bind(*filters.before));

    PreparedQuery prepared;
    const QString limitBind = bind(limit);
    prepared.sql =
        QStringLiteral("SELECT a.id FROM %1 WHERE %2 ORDER BY a.published_at DESC, a.id DESC LIMIT %3")
            .arg(match ? QStringLiteral("article_fts JOIN article a ON a.id = article_fts.rowid")
                       : QStringLiteral("article a"),
                 terms.join(QStringLiteral(" AND ")), limitBind);
    prepared.binds = binds;
    Statement statement(db_, prepared, "saved_search match");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bindAll(prepared.binds)) return failure;
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        ids->append(statement.integer64(0));
    }
}

}  // namespace tide::storage
