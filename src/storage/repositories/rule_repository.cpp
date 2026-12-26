#include "storage/repositories/rule_repository.h"

#include <QVariant>

#include "storage/repositories/statement.h"
#include "storage/repositories/transaction.h"

namespace tide::storage {
namespace {

using core::RuleDefinition;
using core::RuleScope;

const char* const kRuleColumns =
    "SELECT id, name, enabled, scope_type, scope_folder_id, scope_feed_id, match_json, "
    "action_json, stop, position, created_at FROM rule ";

QString scopeName(RuleScope scope) {
    switch (scope) {
        case RuleScope::All:
            return QStringLiteral("all");
        case RuleScope::Folder:
            return QStringLiteral("folder");
        case RuleScope::Feed:
            return QStringLiteral("feed");
    }
    return QStringLiteral("all");
}

QVariant idWhen(bool condition, qint64 id) {
    return condition ? QVariant(id) : QVariant();
}

StoredRule readRule(const Statement& row) {
    StoredRule rule;
    rule.definition.id = row.integer64(0);
    rule.name = row.text(1);
    rule.definition.enabled = row.boolean(2);
    const QString scope = row.text(3);
    if (scope == QLatin1String("folder")) {
        rule.definition.scope = RuleScope::Folder;
        rule.definition.scopeId = row.integer64(4);
    } else if (scope == QLatin1String("feed")) {
        rule.definition.scope = RuleScope::Feed;
        rule.definition.scopeId = row.integer64(5);
    }
    rule.definition.matchJson = row.text(6);
    rule.definition.actionJson = row.text(7);
    rule.definition.stop = row.boolean(8);
    rule.definition.position = row.integer(9);
    rule.createdAt = row.integer64(10);
    return rule;
}

template <typename OnRow>
std::optional<StorageError> run(Database& db, const QByteArray& sql, const QVector<QVariant>& binds,
                                const char* context, OnRow onRow) {
    Statement statement(db, sql, context);
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bindAll(binds)) return failure;
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        onRow(statement);
    }
}

std::optional<StorageError> run(Database& db, const QByteArray& sql, const QVector<QVariant>& binds,
                                const char* context) {
    return run(db, sql, binds, context, [](const Statement&) {});
}

std::optional<StorageError> validate(const StoredRule& rule) {
    QString problem;
    if (rule.name.trimmed().isEmpty()) {
        problem = QStringLiteral("The rule needs a name");
    } else {
        if (const auto error = core::checkRule(rule.definition)) problem = error->toString();
    }
    if (problem.isEmpty()) return std::nullopt;
    return StorageError{StorageErrorCode::Statement, problem, QStringLiteral("rule save")};
}

}  // namespace

RuleRepository::RuleRepository(Database& db) : db_(db) {}

std::optional<StorageError> RuleRepository::insert(const StoredRule& rule, qint64* id) {
    if (auto failure = validate(rule)) return failure;
    const RuleDefinition& definition = rule.definition;
    if (auto failure =
            run(db_,
                "INSERT INTO rule (name, enabled, scope_type, scope_folder_id, scope_feed_id, "
                "match_json, action_json, stop, created_at, position) "
                "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, "
                "(SELECT COALESCE(MAX(position) + 1, 0) FROM rule))",
                {rule.name.trimmed(), definition.enabled, scopeName(definition.scope),
                 idWhen(definition.scope == RuleScope::Folder, definition.scopeId),
                 idWhen(definition.scope == RuleScope::Feed, definition.scopeId),
                 definition.matchJson, definition.actionJson, definition.stop, rule.createdAt},
                "rule insert")) {
        return failure;
    }
    *id = lastInsertRowId(db_);
    return std::nullopt;
}

std::optional<StorageError> RuleRepository::update(const StoredRule& rule) {
    if (auto failure = validate(rule)) return failure;
    const RuleDefinition& definition = rule.definition;
    return run(db_,
               "UPDATE rule SET name = ?1, enabled = ?2, scope_type = ?3, scope_folder_id = ?4, "
               "scope_feed_id = ?5, match_json = ?6, action_json = ?7, stop = ?8 WHERE id = ?9",
               {rule.name.trimmed(), definition.enabled, scopeName(definition.scope),
                idWhen(definition.scope == RuleScope::Folder, definition.scopeId),
                idWhen(definition.scope == RuleScope::Feed, definition.scopeId),
                definition.matchJson, definition.actionJson, definition.stop, definition.id},
               "rule update");
}

std::optional<StorageError> RuleRepository::setEnabled(qint64 ruleId, bool enabled) {
    return run(db_, "UPDATE rule SET enabled = ?2 WHERE id = ?1", {ruleId, enabled}, "rule enable");
}

std::optional<StorageError> RuleRepository::remove(qint64 ruleId) {
    return run(db_, "DELETE FROM rule WHERE id = ?1", {ruleId}, "rule delete");
}

std::optional<StorageError> RuleRepository::reorder(const QVector<qint64>& ruleIds) {
    QVector<StoredRule> rules;
    if (auto failure = list(&rules)) return failure;
    QVector<qint64> order;
    for (const qint64 id : ruleIds) {
        if (!order.contains(id)) order.append(id);
    }
    for (const StoredRule& rule : std::as_const(rules)) {
        if (!order.contains(rule.definition.id)) order.append(rule.definition.id);
    }
    Transaction transaction(db_, "rule reorder");
    if (auto failure = transaction.failure()) return failure;
    for (qsizetype position = 0; position < order.size(); ++position) {
        if (auto failure = run(db_, "UPDATE rule SET position = ?2 WHERE id = ?1",
                               {order.at(position), static_cast<int>(position)}, "rule reorder")) {
            return failure;
        }
    }
    return transaction.commit();
}

std::optional<StorageError> RuleRepository::list(QVector<StoredRule>* out) {
    return run(db_, QByteArray(kRuleColumns) + "ORDER BY position, id", {}, "rule list",
               [out](const Statement& row) { out->append(readRule(row)); });
}

std::optional<StorageError> RuleRepository::enabled(QVector<RuleDefinition>* out) {
    return run(db_, QByteArray(kRuleColumns) + "WHERE enabled = 1 ORDER BY position, id", {},
               "rules enabled",
               [out](const Statement& row) { out->append(readRule(row).definition); });
}

std::optional<StorageError> RuleRepository::get(qint64 ruleId, StoredRule* out, bool* found) {
    *found = false;
    return run(db_, QByteArray(kRuleColumns) + "WHERE id = ?1", {ruleId}, "rule get",
               [out, found](const Statement& row) {
                   *out = readRule(row);
                   *found = true;
               });
}

std::optional<StorageError> RuleRepository::countForFolder(qint64 folderId, int* out) {
    // UNION, not UNION ALL, so a damaged tree with a cycle still ends.
    return run(db_,
               "WITH RECURSIVE tree(id) AS (SELECT ?1 UNION "
               "SELECT f.id FROM folder f JOIN tree t ON f.parent_id = t.id) "
               "SELECT COUNT(*) FROM rule WHERE scope_folder_id IN (SELECT id FROM tree)",
               {folderId}, "rule count for folder",
               [out](const Statement& row) { *out = row.integer(0); });
}

std::optional<StorageError> RuleRepository::countForFeed(qint64 feedId, int* out) {
    return run(db_, "SELECT COUNT(*) FROM rule WHERE scope_feed_id = ?1", {feedId},
               "rule count for feed", [out](const Statement& row) { *out = row.integer(0); });
}

std::optional<StorageError> RuleRepository::ancestorFolders(qint64 feedId, QSet<qint64>* out) {
    return run(db_,
               "WITH RECURSIVE up(id) AS ("
               "SELECT folder_id FROM feed WHERE id = ?1 AND folder_id IS NOT NULL UNION "
               "SELECT f.parent_id FROM folder f JOIN up ON f.id = up.id "
               "WHERE f.parent_id IS NOT NULL) SELECT id FROM up",
               {feedId}, "feed ancestor folders",
               [out](const Statement& row) { out->insert(row.integer64(0)); });
}

}  // namespace tide::storage
