#include "storage/repositories/query_builder.h"
#include "storage/repositories/dashboard_repository.h"

#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <functional>

#include "storage/repositories/statement.h"
#include "storage/repositories/transaction.h"

namespace tide::storage {
namespace {

using tide::ArticleListItem;
using tide::Scope;

const QString kItemColumns = QStringLiteral(
    "a.id, a.feed_id, COALESCE(NULLIF(f.custom_title, ''), f.title), a.title, "
    "substr(COALESCE(a.summary, a.content_text, ''), 1, 240), a.author, a.hash, a.published_at, "
    "a.is_read, a.is_starred, (a.note IS NOT NULL AND a.note <> ''), "
    "EXISTS(SELECT 1 FROM enclosure e WHERE e.article_id = a.id), "
    "EXISTS(SELECT 1 FROM article_tag tg WHERE tg.article_id = a.id)");
constexpr int kItemColumnCount = 13;

ArticleListItem readItem(const Statement& statement) {
    ArticleListItem item;
    item.id = statement.integer64(0);
    item.feedId = statement.integer64(1);
    item.feedTitle = statement.text(2);
    item.title = statement.text(3);
    item.excerpt = statement.text(4);
    item.author = statement.text(5);
    item.hash = statement.text(6);
    item.publishedAt = statement.integer64(7);
    item.isRead = statement.boolean(8);
    item.isStarred = statement.boolean(9);
    item.hasNote = statement.boolean(10);
    item.hasEnclosure = statement.boolean(11);
    item.hasTags = statement.boolean(12);
    return item;
}

// Collects values in placeholder order.
class Binds {
public:
    QString add(const QVariant& value) {
        values_.append(value);
        return QStringLiteral("?%1").arg(values_.size());
    }
    const QVector<QVariant>& values() const { return values_; }

private:
    QVector<QVariant> values_;
};

using RowFn = std::function<void(const Statement&)>;

std::optional<StorageError> runQuery(Database& db, const QString& sql,
                                     const QVector<QVariant>& binds, const char* context,
                                     const RowFn& onRow = {}) {
    Statement statement(db, sql, context);
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bindAll(binds)) return failure;
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        if (onRow) onRow(statement);
    }
}

QString kindName(DashboardWidgetKind kind) {
    switch (kind) {
        case DashboardWidgetKind::Feed:
            return QStringLiteral("feed");
        case DashboardWidgetKind::Folder:
            return QStringLiteral("folder");
        case DashboardWidgetKind::Tag:
            return QStringLiteral("tag");
        case DashboardWidgetKind::SavedSearch:
            return QStringLiteral("saved_search");
        case DashboardWidgetKind::SmartView:
            break;
    }
    return QStringLiteral("smart_view");
}

// The CHECK constraint keeps any other text out of the table.
DashboardWidgetKind kindFromName(const QString& name) {
    for (const auto kind : {DashboardWidgetKind::Feed, DashboardWidgetKind::Folder,
                            DashboardWidgetKind::Tag, DashboardWidgetKind::SavedSearch}) {
        if (kindName(kind) == name) return kind;
    }
    return DashboardWidgetKind::SmartView;
}

// Feeds in a folder and everything below it.
QString feedsUnder(const QString& folderBind) {
    return QStringLiteral(
               "a.feed_id IN (SELECT id FROM feed WHERE folder_id IN ("
               "WITH RECURSIVE tree(id, depth) AS (SELECT id, 0 FROM folder WHERE id = %1 "
               "UNION ALL SELECT c.id, t.depth + 1 FROM folder c JOIN tree t ON c.parent_id = t.id "
               "WHERE t.depth < %2) SELECT id FROM tree))")
        .arg(folderBind, QString::number(core::kMaxFolderDepth));
}

const QString kHasTag = QStringLiteral(
    "EXISTS (SELECT 1 FROM article_tag t WHERE t.article_id = a.id AND t.tag_id = %1)");

// The WHERE clause of a saved search, over `article a`.
QString searchWhere(const core::SearchQuery& query, Binds& binds) {
    if (query.isEmpty() || !query.unresolved.isEmpty() || !query.ambiguous.isEmpty()) {
        return QStringLiteral("0");
    }
    QStringList terms{QStringLiteral("a.is_hidden = 0")};
    const QString match = QStringLiteral(
        "a.id %1 (SELECT rowid FROM article_fts "
        "WHERE article_fts MATCH %2)");
    if (!query.matchExpression.isEmpty()) {
        terms << match.arg(QStringLiteral("IN"), binds.add(query.matchExpression));
    }
    for (const QString& literal : query.literalTerms) terms << literalTermSql(binds.add(literal));
    if (!query.excludedTerms.isEmpty()) {
        terms << match.arg(QStringLiteral("NOT IN"), binds.add(query.excludedMatch()));
    }
    const core::SearchFilters& filters = query.filters;
    if (filters.feedId) terms << QStringLiteral("a.feed_id = %1").arg(binds.add(*filters.feedId));
    if (filters.folderId) terms << feedsUnder(binds.add(*filters.folderId));
    if (filters.tagId) terms << kHasTag.arg(binds.add(*filters.tagId));
    if (filters.isUnread) {
        terms << QStringLiteral("a.is_read = %1").arg(*filters.isUnread ? 0 : 1);
    }
    if (filters.isStarred) {
        terms << QStringLiteral("a.is_starred = %1").arg(*filters.isStarred ? 1 : 0);
    }
    if (filters.hasNote) {
        terms << (*filters.hasNote ? QStringLiteral("COALESCE(a.note, '') <> ''")
                                   : QStringLiteral("COALESCE(a.note, '') = ''"));
    }
    if (filters.after) {
        terms << QStringLiteral("a.published_at >= %1").arg(binds.add(*filters.after));
    }
    if (filters.before) {
        terms << QStringLiteral("a.published_at < %1").arg(binds.add(*filters.before));
    }
    return terms.join(QStringLiteral(" AND "));
}

// Unread, visible articles of a scope. nullopt for a scope that is not a stored view.
std::optional<QString> unreadWhere(const Scope& scope, qint64 todayStart, Binds& binds) {
    const QString unread = QStringLiteral("a.is_read = 0 AND a.is_hidden = 0");
    const QString both = unread + QStringLiteral(" AND ");
    switch (scope.kind) {
        case Scope::Kind::All:
        case Scope::Kind::Unread:
            return unread;
        case Scope::Kind::Starred:
            return both + QStringLiteral("a.is_starred = 1");
        case Scope::Kind::Today:
            return both + QStringLiteral("a.published_at >= ") + binds.add(todayStart);
        case Scope::Kind::Feed:
            return both + QStringLiteral("a.feed_id = ") + binds.add(scope.id);
        case Scope::Kind::Folder:
            if (scope.recursive) return both + feedsUnder(binds.add(scope.id));
            return both + QStringLiteral("a.feed_id IN (SELECT id FROM feed WHERE folder_id = %1)")
                              .arg(binds.add(scope.id));
        case Scope::Kind::Tag:
            return both + kHasTag.arg(binds.add(scope.id));
        case Scope::Kind::Search:
        case Scope::Kind::Digest:
            break;
    }
    return std::nullopt;
}

StorageError unsupportedScope() {
    return StorageError{StorageErrorCode::Statement,
                        QStringLiteral("this scope is not a stored view"),
                        QStringLiteral("dashboard unread")};
}

std::optional<StorageError> countRows(Database& db, const QString& where, const Binds& binds,
                                      int* count) {
    *count = 0;
    return runQuery(db, QStringLiteral("SELECT COUNT(*) FROM article a WHERE ") + where,
                    binds.values(), "dashboard count",
                    [count](const Statement& row) { *count = row.integer(0); });
}

std::optional<StorageError> collectIds(Database& db, const QString& where, const Binds& binds,
                                       QVector<qint64>* out) {
    return runQuery(db, QStringLiteral("SELECT a.id FROM article a WHERE ") + where, binds.values(),
                    "dashboard ids",
                    [out](const Statement& row) { out->append(row.integer64(0)); });
}

}  // namespace

DashboardRepository::DashboardRepository(Database& db) : db_(db) {}

std::optional<StorageError> DashboardRepository::list(QVector<DashboardWidget>* out) {
    return runQuery(db_,
                    QStringLiteral("SELECT id, kind, title, config_json, position, column_span, "
                                   "max_items, created_at FROM dashboard_widget "
                                   "ORDER BY position, id"),
                    {}, "dashboard list", [out](const Statement& row) {
                        DashboardWidget widget;
                        widget.id = row.integer64(0);
                        widget.kind = kindFromName(row.text(1));
                        widget.title = row.text(2);
                        widget.configJson = row.text(3);
                        widget.position = row.integer(4);
                        widget.columnSpan = row.integer(5);
                        widget.maxItems = row.integer(6);
                        widget.createdAt = row.integer64(7);
                        out->append(widget);
                    });
}

std::optional<StorageError> DashboardRepository::insert(const DashboardWidget& widget, qint64* id) {
    auto failure =
        runQuery(db_,
                 QStringLiteral("INSERT INTO dashboard_widget (kind, title, config_json, position, "
                                "column_span, max_items, created_at) VALUES (?1, ?2, ?3, "
                                "(SELECT COALESCE(MAX(position) + 1, 0) FROM dashboard_widget), "
                                "?4, ?5, ?6)"),
                 {kindName(widget.kind), widget.title.isNull() ? QStringLiteral("") : widget.title,
                  widget.configJson, widget.columnSpan, widget.maxItems, widget.createdAt},
                 "dashboard insert");
    if (!failure) *id = lastInsertRowId(db_);
    return failure;
}

std::optional<StorageError> DashboardRepository::update(const DashboardWidget& widget) {
    return runQuery(
        db_,
        QStringLiteral("UPDATE dashboard_widget SET kind = ?1, title = ?2, config_json = ?3, "
                       "column_span = ?4, max_items = ?5 WHERE id = ?6"),
        {kindName(widget.kind), widget.title.isNull() ? QStringLiteral("") : widget.title,
         widget.configJson, widget.columnSpan, widget.maxItems, widget.id},
        "dashboard update");
}

std::optional<StorageError> DashboardRepository::remove(qint64 widgetId) {
    return runQuery(db_, QStringLiteral("DELETE FROM dashboard_widget WHERE id = ?1"), {widgetId},
                    "dashboard delete");
}

std::optional<StorageError> DashboardRepository::reorder(const QVector<qint64>& widgetIds) {
    Transaction transaction(db_, "dashboard reorder");
    if (auto failure = transaction.failure()) return failure;

    QVector<DashboardWidget> widgets;
    if (auto failure = list(&widgets)) return failure;
    const auto rank = [&widgetIds](const DashboardWidget& widget) {
        const qsizetype index = widgetIds.indexOf(widget.id);
        return index < 0 ? widgetIds.size() : index;
    };
    std::stable_sort(
        widgets.begin(), widgets.end(),
        [&rank](const DashboardWidget& a, const DashboardWidget& b) { return rank(a) < rank(b); });
    for (qsizetype index = 0; index < widgets.size(); ++index) {
        if (auto failure = runQuery(
                db_, QStringLiteral("UPDATE dashboard_widget SET position = ?1 WHERE id = ?2"),
                {static_cast<int>(index), widgets.at(index).id}, "dashboard reorder")) {
            return failure;
        }
    }
    return transaction.commit();
}

std::optional<StorageError> DashboardRepository::isSeeded(bool* seeded) {
    *seeded = false;
    return runQuery(db_, QStringLiteral("SELECT 1 FROM meta WHERE key = 'dashboard_seeded'"), {},
                    "dashboard seed read", [seeded](const Statement&) { *seeded = true; });
}

std::optional<StorageError> DashboardRepository::markSeeded() {
    return runQuery(db_,
                    QStringLiteral("INSERT INTO meta (key, value) VALUES ('dashboard_seeded', '1') "
                                   "ON CONFLICT (key) DO NOTHING"),
                    {}, "dashboard seed write");
}

std::optional<StorageError> DashboardRepository::unreadCount(const Scope& scope, qint64 todayStart,
                                                             int* count) {
    Binds binds;
    const auto where = unreadWhere(scope, todayStart, binds);
    if (!where) return unsupportedScope();
    return countRows(db_, *where, binds, count);
}

std::optional<StorageError> DashboardRepository::unreadIds(const Scope& scope, qint64 todayStart,
                                                           QVector<qint64>* out) {
    Binds binds;
    const auto where = unreadWhere(scope, todayStart, binds);
    if (!where) return unsupportedScope();
    return collectIds(db_, *where, binds, out);
}

std::optional<StorageError> DashboardRepository::searchHeadlines(const core::SearchQuery& query,
                                                                 int limit,
                                                                 QVector<ArticleListItem>* out) {
    Binds binds;
    const QString where = searchWhere(query, binds);
    const QString limitBind = binds.add(limit);
    return runQuery(db_,
                    QStringLiteral("SELECT %1 FROM article a JOIN feed f ON f.id = a.feed_id "
                                   "WHERE %2 ORDER BY a.published_at DESC, a.id DESC LIMIT %3")
                        .arg(kItemColumns, where, limitBind),
                    binds.values(), "dashboard search",
                    [out](const Statement& row) { out->append(readItem(row)); });
}

std::optional<StorageError> DashboardRepository::searchUnreadCount(const core::SearchQuery& query,
                                                                   int* count) {
    Binds binds;
    const QString where = QStringLiteral("a.is_read = 0 AND ") + searchWhere(query, binds);
    return countRows(db_, where, binds, count);
}

std::optional<StorageError> DashboardRepository::searchUnreadIds(const core::SearchQuery& query,
                                                                 QVector<qint64>* out) {
    Binds binds;
    const QString where = QStringLiteral("a.is_read = 0 AND ") + searchWhere(query, binds);
    return collectIds(db_, where, binds, out);
}

std::optional<StorageError> DashboardRepository::briefingRows(qint64 since, int limit,
                                                              QVector<BriefingRow>* out) {
    return runQuery(db_,
                    QStringLiteral("SELECT %1, f.folder_id FROM article a "
                                   "JOIN feed f ON f.id = a.feed_id "
                                   "WHERE a.is_hidden = 0 AND a.published_at >= ?1 "
                                   "ORDER BY a.published_at DESC, a.id DESC LIMIT ?2")
                        .arg(kItemColumns),
                    {since, limit}, "briefing", [out](const Statement& row) {
                        BriefingRow entry;
                        entry.item = readItem(row);
                        if (!row.isNull(kItemColumnCount)) {
                            entry.folderId = row.integer64(kItemColumnCount);
                        }
                        out->append(entry);
                    });
}

std::optional<StorageError> DashboardRepository::tagIdsSince(qint64 since,
                                                             QHash<qint64, QVector<qint64>>* out) {
    return runQuery(db_,
                    QStringLiteral("SELECT t.article_id, t.tag_id FROM article a "
                                   "JOIN article_tag t ON t.article_id = a.id "
                                   "WHERE a.is_hidden = 0 AND a.published_at >= ?1 "
                                   "ORDER BY t.article_id, t.tag_id"),
                    {since}, "briefing tags", [out](const Statement& row) {
                        (*out)[row.integer64(0)].append(row.integer64(1));
                    });
}

}  // namespace tide::storage
