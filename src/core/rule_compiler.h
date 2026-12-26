// Turns a stored rule (match and action JSON) into a checked, ready-to-run form.
//
// All validation happens here, when a rule is saved or loaded. Anything the compiler does not
// recognise is an error rather than being skipped: a typo must not become a rule that silently
// never fires.
//
// Match JSON:
//   {"version": 1, "all": [ {"field": "title", "op": "contains", "value": "x"}, ... ]}
// A node is {"all": [...]}, {"any": [...]}, {"not": {...}} or a condition. The root is any node
// plus "version". "case_sensitive" is optional and defaults to false.
//
// Action JSON:
//   {"version": 1, "actions": [ {"type": "star"}, {"type": "tag", "arg": "News"} ]}
// Types: mark_read, star, tag, notify, hide, webhook, stop. Only tag and webhook take an "arg".
#pragma once

#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>
#include <vector>

namespace tide::core {

inline constexpr int kMaxRuleDepth = 8;  // Nodes from the root to the deepest condition.
inline constexpr int kMaxRulePatternLength = 512;

enum class RuleField { Title, Content, Author, Url, Domain, HasEnclosure, WordCount };

enum class RuleOp {
    Contains,
    NotContains,
    Equals,
    StartsWith,
    EndsWith,
    Matches,
    InDomain,
    Gt,
    Lt
};

struct RuleCondition {
    RuleField field = RuleField::Title;
    RuleOp op = RuleOp::Contains;
    bool caseSensitive = false;
    QString text;              // Text operators. NFC; for InDomain, the lower-case ASCII host.
    qint64 number = 0;         // WordCount.
    bool flag = false;         // HasEnclosure.
    QRegularExpression regex;  // Matches, already compiled.
};

struct RuleNode {
    enum class Kind { All, Any, Not, Condition };

    Kind kind = Kind::Condition;
    std::vector<RuleNode> children;  // All/Any: one or more. Not: exactly one.
    RuleCondition condition;         // Condition only.
};

struct RuleAction {
    enum class Kind { MarkRead, Star, AddTag, Notify, Hide, EnqueueWebhook, Stop };

    Kind kind = Kind::MarkRead;
    QString arg;  // Tag name for AddTag, webhook target key for EnqueueWebhook.
};

enum class RuleScope { All, Folder, Feed };

// A rule as it is stored.
struct RuleDefinition {
    qint64 id = 0;
    bool enabled = true;
    RuleScope scope = RuleScope::All;
    qint64 scopeId = 0;  // Folder or feed id; must be 0 for RuleScope::All.
    QString matchJson;
    QString actionJson;
    bool stop = false;
    int position = 0;
};

struct CompiledRule {
    qint64 id = 0;
    bool enabled = true;
    RuleScope scope = RuleScope::All;
    qint64 scopeId = 0;
    int position = 0;
    bool stop = false;  // The stored flag, or a "stop" action.
    RuleNode match;
    QVector<RuleAction> actions;
};

struct RuleError {
    QString path;     // Where the problem is, such as "match.all[1].op".
    QString message;  // A sentence for the user.

    QString toString() const { return path + QStringLiteral(": ") + message; }
};

struct RuleCompileResult {
    std::optional<CompiledRule> rule;  // Set exactly when compilation succeeded.
    RuleError error;

    bool ok() const { return rule.has_value(); }
};

class RuleCompiler {
public:
    RuleCompiler() = delete;

    static RuleCompileResult compile(const RuleDefinition& definition);
};

// Rules with a condition a language model decides: {"op": "ai_matches", "value": "<description>"}
// anywhere match JSON allows a condition. RuleCompiler::compile() refuses it, so ingest never runs
// such a rule; services/ai_rules.h does, after ingest.
inline constexpr int kMaxAiConditionsPerRule = 4;
inline constexpr qsizetype kMaxAiDescriptionLength = 500;

// variants[mask] is the rule with description i replaced by "true" when bit i of the mask is set,
// by "false" otherwise, so the ordinary engine can evaluate it.
struct AiRule {
    QStringList descriptions;
    QVector<CompiledRule> variants;
};

struct AiRuleCompileResult {
    std::optional<AiRule> rule;
    RuleError error;
};

// True when `matchJson` holds an ai_matches condition.
bool usesAiMatch(const QString& matchJson);
AiRuleCompileResult compileAiRule(const RuleDefinition& definition);

// What is wrong with a rule of either kind, or nothing when it can be stored.
std::optional<RuleError> checkRule(const RuleDefinition& definition);

}  // namespace tide::core
