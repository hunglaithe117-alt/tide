#include "storage/repositories/publish_target_repository.h"

#include "storage/repositories/statement.h"

namespace tide::storage {
namespace {

using Source = PublishTarget::Source;
using Refresh = PublishTarget::Refresh;

constexpr char kColumns[] =
    "SELECT id, name, source_kind, source_id, output_dir, format, json_feed, refresh_mode, "
    "interval_minutes, max_items, last_published_at, last_error, enabled, created_at "
    "FROM publish_target ";

QString sourceText(Source source) {
    switch (source) {
        case Source::All:
            return QStringLiteral("all");
        case Source::Folder:
            return QStringLiteral("folder");
        case Source::Tag:
            return QStringLiteral("tag");
        case Source::SavedSearch:
            return QStringLiteral("saved_search");
    }
    return QStringLiteral("all");
}

Source sourceFromText(const QString& text) {
    if (text == QLatin1String("folder")) return Source::Folder;
    if (text == QLatin1String("tag")) return Source::Tag;
    if (text == QLatin1String("saved_search")) return Source::SavedSearch;
    return Source::All;
}

QString refreshText(Refresh refresh) {
    switch (refresh) {
        case Refresh::OnChange:
            return QStringLiteral("on_change");
        case Refresh::Timer:
            return QStringLiteral("timer");
        case Refresh::Manual:
            return QStringLiteral("manual");
    }
    return QStringLiteral("manual");
}

Refresh refreshFromText(const QString& text) {
    if (text == QLatin1String("on_change")) return Refresh::OnChange;
    if (text == QLatin1String("timer")) return Refresh::Timer;
    return Refresh::Manual;
}

QString formatText(const PublishTarget& target) {
    if (target.rss == target.html) return QStringLiteral("both");
    return target.rss ? QStringLiteral("rss") : QStringLiteral("html");
}

// The configurable columns, in the order both writes number them.
QVector<QVariant> configBinds(const PublishTarget& target) {
    return {target.name,
            sourceText(target.source),
            target.source == Source::All ? QVariant() : QVariant(target.sourceId),
            target.outputDir,
            formatText(target),
            target.jsonFeed,
            refreshText(target.refresh),
            target.intervalMinutes,
            target.maxItems,
            target.enabled};
}

std::optional<StorageError> run(Database& db, const char* sql, const QVector<QVariant>& binds,
                                const char* context) {
    Statement statement(db, sql, context);
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bindAll(binds)) return failure;
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> readRows(Database& db, const char* tail, const QVector<QVariant>& binds,
                                     QVector<PublishTarget>* out) {
    Statement statement(db, QByteArray(kColumns) + tail, "publish_target list");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bindAll(binds)) return failure;
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        PublishTarget target;
        target.id = statement.integer64(0);
        target.name = statement.text(1);
        target.source = sourceFromText(statement.text(2));
        target.sourceId = statement.integer64(3);
        target.outputDir = statement.text(4);
        const QString format = statement.text(5);
        target.rss = format != QLatin1String("html");
        target.html = format != QLatin1String("rss");
        target.jsonFeed = statement.boolean(6);
        target.refresh = refreshFromText(statement.text(7));
        target.intervalMinutes = statement.integer(8);
        target.maxItems = statement.integer(9);
        target.lastPublishedAt = statement.integer64(10);
        target.lastError = statement.text(11);
        target.enabled = statement.boolean(12);
        target.createdAt = statement.integer64(13);
        out->append(target);
    }
}

}  // namespace

PublishTargetRepository::PublishTargetRepository(Database& db) : db_(db) {}

std::optional<StorageError> PublishTargetRepository::insert(const PublishTarget& target,
                                                            qint64* id) {
    QVector<QVariant> binds = configBinds(target);
    binds.append(target.createdAt);
    if (auto failure = run(db_,
                           "INSERT INTO publish_target (name, source_kind, source_id, output_dir, "
                           "format, json_feed, refresh_mode, interval_minutes, max_items, enabled, "
                           "created_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)",
                           binds, "publish_target insert")) {
        return failure;
    }
    *id = lastInsertRowId(db_);
    return std::nullopt;
}

std::optional<StorageError> PublishTargetRepository::update(const PublishTarget& target) {
    QVector<QVariant> binds = configBinds(target);
    binds.append(target.id);
    return run(db_,
               "UPDATE publish_target SET name = ?1, source_kind = ?2, source_id = ?3, "
               "output_dir = ?4, format = ?5, json_feed = ?6, refresh_mode = ?7, "
               "interval_minutes = ?8, max_items = ?9, enabled = ?10 WHERE id = ?11",
               binds, "publish_target update");
}

std::optional<StorageError> PublishTargetRepository::remove(qint64 id) {
    return run(db_, "DELETE FROM publish_target WHERE id = ?1", {id}, "publish_target delete");
}

std::optional<StorageError> PublishTargetRepository::list(QVector<PublishTarget>* out) {
    return readRows(db_, "ORDER BY name COLLATE NOCASE, id", {}, out);
}

std::optional<StorageError> PublishTargetRepository::get(qint64 id, PublishTarget* out,
                                                         bool* found) {
    QVector<PublishTarget> rows;
    if (auto failure = readRows(db_, "WHERE id = ?1", {id}, &rows)) return failure;
    *found = !rows.isEmpty();
    if (*found) *out = rows.first();
    return std::nullopt;
}

std::optional<StorageError> PublishTargetRepository::recordResult(qint64 id, qint64 now,
                                                                  const QString& error) {
    if (error.isEmpty()) {
        return run(db_,
                   "UPDATE publish_target SET last_published_at = ?1, last_error = NULL "
                   "WHERE id = ?2",
                   {now, id}, "publish_target result");
    }
    return run(db_, "UPDATE publish_target SET last_error = ?1 WHERE id = ?2", {error, id},
               "publish_target result");
}

}  // namespace tide::storage
