// A rule while it is being edited, and its translation to and from the stored JSON.
//
// A draft can hold what the compiler would refuse, such as a half-typed value; compiling the
// result of toDefinition() is what decides whether it can be saved. Field, operator and action
// names stay text, so a rule using one this version has no control for survives an edit.
#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

#include "core/rule_compiler.h"

namespace tide::ui {

// The draft field of a condition that a language model decides (see services/ai_rules.h). Its
// operator has the same name.
inline const QString kAiField = QStringLiteral("ai_matches");

struct DraftNode {
    // None is "not": it holds when no child does.
    enum class Kind { All, Any, None, Condition };

    Kind kind = Kind::Condition;
    QVector<DraftNode> children;  // Groups only.

    QString field = QStringLiteral("title");
    QString op = QStringLiteral("contains");
    QString value;  // As typed: "300" for a number, "true" or "false" for a yes/no field.
    bool caseSensitive = false;

    bool operator==(const DraftNode& other) const;
    bool operator!=(const DraftNode& other) const { return !(*this == other); }

    static DraftNode group(Kind kind, QVector<DraftNode> children = {});
    static DraftNode condition(const QString& field, const QString& op, const QString& value,
                               bool caseSensitive = false);
};

struct DraftAction {
    QString type = QStringLiteral("mark_read");
    QString arg;

    bool operator==(const DraftAction& other) const {
        return type == other.type && arg == other.arg;
    }
};

// Whether an action needs `arg`: a tag name or a webhook's key.
bool actionTakesArgument(const QString& type);

struct RuleDraft {
    qint64 id = 0;
    QString name;
    bool enabled = true;
    core::RuleScope scope = core::RuleScope::All;
    qint64 scopeId = 0;
    bool stop = false;
    int position = 0;
    DraftNode match = DraftNode::group(DraftNode::Kind::All);  // Always a group.
    QVector<DraftAction> actions;

    core::RuleDefinition toDefinition() const;
    // nullopt when the JSON is not a rule at all.
    static std::optional<RuleDraft> fromDefinition(const core::RuleDefinition& definition,
                                                   const QString& name);
};

// Where in a draft a compile error belongs.
struct DraftErrorPlace {
    enum class Area { Rule, Condition, Action };

    Area area = Area::Rule;
    QVector<int> nodePath;  // Child indexes from the root group. Condition only.
    int actionIndex = -1;   // -1: the action list as a whole.
};

DraftErrorPlace locateError(const RuleDraft& draft, const core::RuleError& error);

// Several rules in one file: {"tide_rules": 1, "rules": [{name, enabled, scope, match, ...}]}.
// A folder or feed is written by name, because ids differ between databases.
struct RuleScopeNames {
    QHash<qint64, QString> folders;
    QHash<qint64, QString> feedUrls;
};

QByteArray exportRules(const QVector<RuleDraft>& rules, const RuleScopeNames& names);

struct RuleImport {
    QVector<RuleDraft> rules;  // Compiled successfully; ids are 0.
    // Rules that were left out, one sentence each.
    QStringList problems;
    QString error;  // The file as a whole is unusable.
};

RuleImport importRules(const QByteArray& json, const RuleScopeNames& names);

}  // namespace tide::ui
