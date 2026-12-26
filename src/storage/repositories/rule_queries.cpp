#include "storage/repositories/rule_queries.h"

#include <QString>

#include "storage/repositories/statement.h"

namespace tide::storage {

std::optional<StorageError> newestArticleIds(Database& db, const tide::Scope& scope, int limit,
                                             QVector<qint64>* out) {
    QString where = QStringLiteral("?1 = 0");
    if (scope.kind == tide::Scope::Kind::Feed) {
        where = QStringLiteral("feed_id = ?1");
    } else if (scope.kind == tide::Scope::Kind::Folder) {
        where = QStringLiteral(
                    "feed_id IN (SELECT id FROM feed WHERE folder_id IN ("
                    "WITH RECURSIVE tree(id, depth) AS (SELECT id, 0 FROM folder WHERE id = ?1 "
                    "UNION ALL SELECT c.id, t.depth + 1 FROM folder c JOIN tree t "
                    "ON c.parent_id = t.id WHERE t.depth < %1) SELECT id FROM tree))")
                    .arg(core::kMaxFolderDepth);
    } else if (scope.kind != tide::Scope::Kind::All) {
        return StorageError{StorageErrorCode::Statement,
                            QStringLiteral("rules apply to a feed, a folder or everything"),
                            QStringLiteral("rule sample")};
    }

    Statement statement(db,
                        QStringLiteral("SELECT id FROM article WHERE %1 "
                                       "ORDER BY published_at DESC, id DESC LIMIT ?2")
                            .arg(where),
                        "rule sample");
    if (auto failure = statement.failure()) return failure;
    const qint64 id = scope.kind == tide::Scope::Kind::All ? 0 : scope.id;
    if (auto failure = statement.bind(1, id)) return failure;
    if (auto failure = statement.bind(2, limit)) return failure;
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        out->append(statement.integer64(0));
    }
}

std::optional<StorageError> hiddenArticles(Database& db, int limit,
                                           QVector<tide::ArticleListItem>* out) {
    Statement statement(db,
                        "SELECT a.id, a.feed_id, COALESCE(NULLIF(f.custom_title, ''), f.title), "
                        "a.title, a.published_at FROM article a JOIN feed f ON f.id = a.feed_id "
                        "WHERE a.is_hidden = 1 ORDER BY a.published_at DESC, a.id DESC LIMIT ?1",
                        "hidden articles");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, limit)) return failure;
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        tide::ArticleListItem item;
        item.id = statement.integer64(0);
        item.feedId = statement.integer64(1);
        item.feedTitle = statement.text(2);
        item.title = statement.text(3);
        item.publishedAt = statement.integer64(4);
        out->append(item);
    }
}

}  // namespace tide::storage
