// The `rule` table: the user's rules, in the order they run.
//
// Match and action JSON go through core::RuleCompiler before they are stored, so a row that was
// written here always compiles.
#pragma once

#include <QSet>
#include <QString>
#include <QVector>

#include <optional>

#include "core/rule_compiler.h"
#include "storage/database.h"

namespace tide::storage {

struct StoredRule {
    QString name;
    core::RuleDefinition definition;
    qint64 createdAt = 0;
};

class RuleRepository {
public:
    explicit RuleRepository(Database& db);

    // Adds the rule after every existing one; `definition.id` and `position` are ignored. A rule
    // that does not compile, has no name, or names a missing feed or folder is refused, and the
    // error's message says why in words for the user.
    std::optional<StorageError> insert(const StoredRule& rule, qint64* id);

    // Everything but the position and the creation time. Same checks as insert().
    std::optional<StorageError> update(const StoredRule& rule);

    std::optional<StorageError> setEnabled(qint64 ruleId, bool enabled);
    std::optional<StorageError> remove(qint64 ruleId);

    // Runs the rules in this order from now on. Rules that are not named keep their relative order
    // after the named ones.
    std::optional<StorageError> reorder(const QVector<qint64>& ruleIds);

    // In running order.
    std::optional<StorageError> list(QVector<StoredRule>* out);
    std::optional<StorageError> enabled(QVector<core::RuleDefinition>* out);
    std::optional<StorageError> get(qint64 ruleId, StoredRule* out, bool* found);

    // Rules that would be deleted with this folder, those of its subfolders included. The user has
    // to see this number before confirming.
    std::optional<StorageError> countForFolder(qint64 folderId, int* out);
    std::optional<StorageError> countForFeed(qint64 feedId, int* out);

    // The feed's folder and every folder above it.
    std::optional<StorageError> ancestorFolders(qint64 feedId, QSet<qint64>* out);

private:
    Database& db_;
};

}  // namespace tide::storage
