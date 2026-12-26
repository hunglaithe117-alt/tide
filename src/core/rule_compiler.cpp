#include "core/rule_compiler.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QStringList>
#include <QUrl>

#include <array>
#include <cmath>
#include <functional>
#include <utility>

namespace tide::core {
namespace {

template <typename Enum>
struct Name {
    const char* text;
    Enum value;
};

constexpr std::array kFields{
    Name<RuleField>{"title", RuleField::Title},
    Name<RuleField>{"content", RuleField::Content},
    Name<RuleField>{"author", RuleField::Author},
    Name<RuleField>{"url", RuleField::Url},
    Name<RuleField>{"domain", RuleField::Domain},
    Name<RuleField>{"has_enclosure", RuleField::HasEnclosure},
    Name<RuleField>{"word_count", RuleField::WordCount},
};

constexpr std::array kOps{
    Name<RuleOp>{"contains", RuleOp::Contains},
    Name<RuleOp>{"not_contains", RuleOp::NotContains},
    Name<RuleOp>{"equals", RuleOp::Equals},
    Name<RuleOp>{"starts_with", RuleOp::StartsWith},
    Name<RuleOp>{"ends_with", RuleOp::EndsWith},
    Name<RuleOp>{"matches", RuleOp::Matches},
    Name<RuleOp>{"in_domain", RuleOp::InDomain},
    Name<RuleOp>{"gt", RuleOp::Gt},
    Name<RuleOp>{"lt", RuleOp::Lt},
};

constexpr std::array kActions{
    Name<RuleAction::Kind>{"mark_read", RuleAction::Kind::MarkRead},
    Name<RuleAction::Kind>{"star", RuleAction::Kind::Star},
    Name<RuleAction::Kind>{"tag", RuleAction::Kind::AddTag},
    Name<RuleAction::Kind>{"notify", RuleAction::Kind::Notify},
    Name<RuleAction::Kind>{"hide", RuleAction::Kind::Hide},
    Name<RuleAction::Kind>{"webhook", RuleAction::Kind::EnqueueWebhook},
    Name<RuleAction::Kind>{"stop", RuleAction::Kind::Stop},
};

template <typename Enum, std::size_t N>
std::optional<Enum> lookUp(const std::array<Name<Enum>, N>& names, const QString& text) {
    for (const Name<Enum>& name : names) {
        if (text == QLatin1String(name.text)) return name.value;
    }
    return std::nullopt;
}

template <typename Enum, std::size_t N>
QString listNames(const std::array<Name<Enum>, N>& names) {
    QStringList list;
    for (const Name<Enum>& name : names) list.append(QString::fromLatin1(name.text));
    return list.join(QStringLiteral(", "));
}

// User text echoed in a message is shortened so an error stays one readable line.
QString quoted(const QString& text) {
    constexpr qsizetype kMax = 40;
    return QLatin1Char('"') +
           (text.size() > kMax ? text.left(kMax) + QStringLiteral("...") : text) + QLatin1Char('"');
}

bool opFitsField(RuleOp op, RuleField field) {
    switch (field) {
        case RuleField::HasEnclosure:
            return op == RuleOp::Equals;
        case RuleField::WordCount:
            return op == RuleOp::Equals || op == RuleOp::Gt || op == RuleOp::Lt;
        case RuleField::Url:
        case RuleField::Domain:
            return op != RuleOp::Gt && op != RuleOp::Lt;
        case RuleField::Title:
        case RuleField::Content:
        case RuleField::Author:
            return op != RuleOp::Gt && op != RuleOp::Lt && op != RuleOp::InDomain;
    }
    return false;
}

// Every method returns false after recording the first error.
class Parser {
public:
    RuleError error;

    bool parseObject(const QString& json, const QString& path, QJsonObject* out) {
        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(json.toUtf8(), &parseError);
        if (parseError.error != QJsonParseError::NoError) {
            return fail(path, QStringLiteral("Not valid JSON: %1 at byte %2")
                                  .arg(parseError.errorString())
                                  .arg(parseError.offset));
        }
        if (!document.isObject()) return fail(path, QStringLiteral("Expected a JSON object"));
        *out = document.object();

        const QJsonValue version = out->take(QStringLiteral("version"));
        if (!version.isDouble() || version.toDouble() != 1.0) {
            return fail(path + QStringLiteral(".version"),
                        QStringLiteral("Expected \"version\": 1"));
        }
        return true;
    }

    bool parseNode(const QJsonValue& value, const QString& path, int depth, RuleNode* out) {
        if (depth > kMaxRuleDepth) {
            return fail(path, QStringLiteral("Conditions are nested more than %1 levels deep")
                                  .arg(kMaxRuleDepth));
        }
        if (!value.isObject()) return fail(path, QStringLiteral("Expected a JSON object"));
        const QJsonObject object = value.toObject();

        const QString all = QStringLiteral("all");
        const QString any = QStringLiteral("any");
        const QString negated = QStringLiteral("not");
        const bool isGroup =
            object.contains(all) || object.contains(any) || object.contains(negated);
        if (!isGroup) {
            out->kind = RuleNode::Kind::Condition;
            return parseCondition(object, path, &out->condition);
        }
        if (object.size() != 1) {
            return fail(path, QStringLiteral("A group holds exactly one of \"all\", \"any\" or "
                                             "\"not\" and nothing else"));
        }
        if (object.contains(negated)) {
            out->kind = RuleNode::Kind::Not;
            out->children.resize(1);
            return parseNode(object.value(negated), path + QStringLiteral(".not"), depth + 1,
                             &out->children.front());
        }

        const QString key = object.contains(all) ? all : any;
        const QString groupPath = path + QLatin1Char('.') + key;
        out->kind = key == all ? RuleNode::Kind::All : RuleNode::Kind::Any;
        if (!object.value(key).isArray()) {
            return fail(groupPath, QStringLiteral("Expected a list of conditions"));
        }
        const QJsonArray items = object.value(key).toArray();
        // An empty "all" would be true for every article, which with "hide" empties a feed.
        if (items.isEmpty()) {
            return fail(groupPath, QStringLiteral("Add at least one condition"));
        }
        out->children.resize(static_cast<std::size_t>(items.size()));
        for (qsizetype i = 0; i < items.size(); ++i) {
            if (!parseNode(items.at(i), QStringLiteral("%1[%2]").arg(groupPath).arg(i), depth + 1,
                           &out->children[static_cast<std::size_t>(i)])) {
                return false;
            }
        }
        return true;
    }

    bool parseActions(QJsonObject object, const QString& path, QVector<RuleAction>* out) {
        const QString actionsPath = path + QStringLiteral(".actions");
        const QJsonValue list = object.take(QStringLiteral("actions"));
        if (!rejectUnknownKeys(object, {}, path)) return false;
        if (!list.isArray()) return fail(actionsPath, QStringLiteral("Expected a list of actions"));
        const QJsonArray items = list.toArray();
        if (items.isEmpty()) return fail(actionsPath, QStringLiteral("Add at least one action"));
        for (qsizetype i = 0; i < items.size(); ++i) {
            RuleAction action;
            if (!parseAction(items.at(i), QStringLiteral("%1[%2]").arg(actionsPath).arg(i),
                             &action)) {
                return false;
            }
            out->append(action);
        }
        return true;
    }

    bool fail(const QString& path, const QString& message) {
        error = RuleError{path, message};
        return false;
    }

private:
    bool rejectUnknownKeys(const QJsonObject& object, const QStringList& known,
                           const QString& path) {
        for (const QString& key : object.keys()) {
            if (!known.contains(key)) {
                return fail(path, QStringLiteral("Unknown key %1").arg(quoted(key)));
            }
        }
        return true;
    }

    bool parseCondition(const QJsonObject& object, const QString& path, RuleCondition* out) {
        if (!rejectUnknownKeys(object,
                               {QStringLiteral("field"), QStringLiteral("op"),
                                QStringLiteral("value"), QStringLiteral("case_sensitive")},
                               path)) {
            return false;
        }

        const QString fieldName = object.value(QStringLiteral("field")).toString();
        const std::optional<RuleField> field = lookUp(kFields, fieldName);
        if (!field) {
            return fail(path + QStringLiteral(".field"),
                        QStringLiteral("Unknown field %1; expected one of: %2")
                            .arg(quoted(fieldName), listNames(kFields)));
        }
        const QString opName = object.value(QStringLiteral("op")).toString();
        const std::optional<RuleOp> op = lookUp(kOps, opName);
        if (!op) {
            return fail(path + QStringLiteral(".op"),
                        QStringLiteral("Unknown operator %1; expected one of: %2")
                            .arg(quoted(opName), listNames(kOps)));
        }
        if (!opFitsField(*op, *field)) {
            return fail(path + QStringLiteral(".op"),
                        QStringLiteral("\"%1\" cannot be used with \"%2\"").arg(opName, fieldName));
        }
        out->field = *field;
        out->op = *op;

        const QJsonValue caseSensitive = object.value(QStringLiteral("case_sensitive"));
        if (!caseSensitive.isUndefined() && !caseSensitive.isBool()) {
            return fail(path + QStringLiteral(".case_sensitive"),
                        QStringLiteral("Expected true or false"));
        }
        out->caseSensitive = caseSensitive.toBool(false);
        return parseValue(object.value(QStringLiteral("value")), path + QStringLiteral(".value"),
                          out);
    }

    bool parseValue(const QJsonValue& value, const QString& path, RuleCondition* out) {
        if (out->field == RuleField::HasEnclosure) {
            if (!value.isBool()) return fail(path, QStringLiteral("Expected true or false"));
            out->flag = value.toBool();
            return true;
        }
        if (out->field == RuleField::WordCount) {
            const double number = value.toDouble(-1.0);
            if (!value.isDouble() || number < 0.0 || number > 1e9 || std::floor(number) != number) {
                return fail(path, QStringLiteral("Expected a whole number, 0 or greater"));
            }
            out->number = static_cast<qint64>(number);
            return true;
        }
        if (!value.isString()) return fail(path, QStringLiteral("Expected text"));
        // Feeds mix composed and decomposed accents; both sides are compared in NFC.
        const QString text = value.toString().normalized(QString::NormalizationForm_C);
        // Every text contains the empty string, so an empty value can only be a mistake. "equals"
        // is the exception: it finds articles without an author.
        if (text.isEmpty() && out->op != RuleOp::Equals) {
            return fail(path, QStringLiteral("The value is empty"));
        }
        if (out->op == RuleOp::InDomain) return parseDomain(text, path, out);
        if (out->op == RuleOp::Matches) return parsePattern(text, path, out);
        out->text = text;
        return true;
    }

    bool parseDomain(const QString& text, const QString& path, RuleCondition* out) {
        const QString host = QString::fromLatin1(QUrl::toAce(text.trimmed()));
        if (host.isEmpty() || host.startsWith(QLatin1Char('.')) ||
            host.contains(QLatin1Char('/')) || host.contains(QLatin1Char(':'))) {
            return fail(path, QStringLiteral("Expected a domain name such as example.com"));
        }
        out->text = host.toLower();
        return true;
    }

    bool parsePattern(const QString& text, const QString& path, RuleCondition* out) {
        if (text.size() > kMaxRulePatternLength) {
            return fail(path, QStringLiteral("The pattern is %1 characters long; the limit is %2")
                                  .arg(text.size())
                                  .arg(kMaxRulePatternLength));
        }
        // Without captures the matcher keeps less state to backtrack through. Unicode properties
        // make \w and \b treat accented letters as letters.
        QRegularExpression::PatternOptions options =
            QRegularExpression::DontCaptureOption | QRegularExpression::UseUnicodePropertiesOption;
        if (!out->caseSensitive) options |= QRegularExpression::CaseInsensitiveOption;
        out->regex = QRegularExpression(text, options);
        if (!out->regex.isValid()) {
            return fail(path, QStringLiteral("The pattern is not valid: %1 at character %2")
                                  .arg(out->regex.errorString())
                                  .arg(out->regex.patternErrorOffset()));
        }
        out->regex.optimize();
        return true;
    }

    bool parseAction(const QJsonValue& value, const QString& path, RuleAction* out) {
        if (!value.isObject()) return fail(path, QStringLiteral("Expected a JSON object"));
        const QJsonObject object = value.toObject();
        if (!rejectUnknownKeys(object, {QStringLiteral("type"), QStringLiteral("arg")}, path)) {
            return false;
        }
        const QString type = object.value(QStringLiteral("type")).toString();
        const std::optional<RuleAction::Kind> kind = lookUp(kActions, type);
        if (!kind) {
            return fail(path + QStringLiteral(".type"),
                        QStringLiteral("Unknown action %1; expected one of: %2")
                            .arg(quoted(type), listNames(kActions)));
        }
        out->kind = *kind;

        const QString argPath = path + QStringLiteral(".arg");
        const QJsonValue arg = object.value(QStringLiteral("arg"));
        const bool wantsArg =
            *kind == RuleAction::Kind::AddTag || *kind == RuleAction::Kind::EnqueueWebhook;
        if (!wantsArg) {
            if (arg.isUndefined()) return true;
            return fail(argPath, QStringLiteral("\"%1\" takes no argument").arg(type));
        }
        out->arg = arg.toString().trimmed();
        if (out->arg.isEmpty()) {
            return fail(argPath, *kind == RuleAction::Kind::AddTag
                                     ? QStringLiteral("Enter a tag name")
                                     : QStringLiteral("Choose a webhook"));
        }
        // A webhook URL is a credential, and rules are stored and exported in plain text.
        if (*kind == RuleAction::Kind::EnqueueWebhook && out->arg.contains(QLatin1Char('/'))) {
            return fail(argPath, QStringLiteral("Expected the name of a webhook, not its URL"));
        }
        return true;
    }
};

bool compileInto(const RuleDefinition& definition, Parser& parser, CompiledRule* rule) {
    if ((definition.scope == RuleScope::All) != (definition.scopeId == 0)) {
        return parser.fail(QStringLiteral("scope"),
                           definition.scope == RuleScope::All
                               ? QStringLiteral("A rule for all feeds cannot name a folder or feed")
                               : QStringLiteral("Choose the folder or feed this rule applies to"));
    }
    rule->id = definition.id;
    rule->enabled = definition.enabled;
    rule->scope = definition.scope;
    rule->scopeId = definition.scopeId;
    rule->position = definition.position;
    rule->stop = definition.stop;

    const QString matchPath = QStringLiteral("match");
    const QString actionPath = QStringLiteral("action");
    QJsonObject match;
    QJsonObject action;
    if (!parser.parseObject(definition.matchJson, matchPath, &match) ||
        !parser.parseNode(match, matchPath, 1, &rule->match) ||
        !parser.parseObject(definition.actionJson, actionPath, &action) ||
        !parser.parseActions(std::move(action), actionPath, &rule->actions)) {
        return false;
    }
    for (const RuleAction& item : std::as_const(rule->actions)) {
        if (item.kind == RuleAction::Kind::Stop) rule->stop = true;
    }
    return true;
}

}  // namespace

RuleCompileResult RuleCompiler::compile(const RuleDefinition& definition) {
    Parser parser;
    CompiledRule rule;
    RuleCompileResult result;
    if (compileInto(definition, parser, &rule)) {
        result.rule = std::move(rule);
    } else {
        result.error = parser.error;
    }
    return result;
}

namespace {

constexpr int kMaxAiJsonDepth = 32;  // compile() has a lower limit and a better message.

QString aiOperator() { return QStringLiteral("ai_matches"); }

bool isAiCondition(const QJsonObject& object) {
    return object.value(QStringLiteral("op")).toString() == aiOperator();
}

// Calls `visit` for every ai_matches condition and puts what it returns in its place. `visit`
// returning nothing stops the walk.
using ConditionVisitor =
    std::function<std::optional<QJsonObject>(const QJsonObject& condition, const QString& path)>;

bool rewrite(QJsonValue* node, const QString& path, int depth, const ConditionVisitor& visit) {
    if (depth > kMaxAiJsonDepth || !node->isObject()) return true;
    QJsonObject object = node->toObject();
    if (isAiCondition(object)) {
        const std::optional<QJsonObject> replacement = visit(object, path);
        if (!replacement) return false;
        *node = *replacement;
        return true;
    }
    for (const char* group : {"all", "any"}) {
        const QString key = QString::fromLatin1(group);
        if (!object.value(key).isArray()) continue;
        QJsonArray items = object.value(key).toArray();
        for (qsizetype i = 0; i < items.size(); ++i) {
            QJsonValue item = items.at(i);
            if (!rewrite(&item, QStringLiteral("%1.%2[%3]").arg(path, key).arg(i), depth + 1,
                         visit)) {
                return false;
            }
            items[i] = item;
        }
        object[key] = items;
    }
    const QString negated = QStringLiteral("not");
    if (object.contains(negated)) {
        QJsonValue child = object.value(negated);
        if (!rewrite(&child, path + QStringLiteral(".not"), depth + 1, visit)) return false;
        object[negated] = child;
    }
    *node = object;
    return true;
}

// The root node carries "version" next to its content, and may itself be the condition.
bool rewriteMatch(QJsonObject* match, const ConditionVisitor& visit) {
    const QJsonValue version = match->take(QStringLiteral("version"));
    QJsonValue root = *match;
    const bool finished = rewrite(&root, QStringLiteral("match"), 1, visit);
    *match = root.toObject();
    if (!version.isUndefined()) match->insert(QStringLiteral("version"), version);
    return finished;
}

QJsonObject constantCondition(bool value) {
    // No article has fewer than 0 words, and none has a billion.
    return {{QStringLiteral("field"), QStringLiteral("word_count")},
            {QStringLiteral("op"), QStringLiteral("lt")},
            {QStringLiteral("value"), value ? 1'000'000'000 : 0}};
}

}  // namespace

bool usesAiMatch(const QString& matchJson) {
    QJsonObject match = QJsonDocument::fromJson(matchJson.toUtf8()).object();
    bool found = false;
    rewriteMatch(&match, [&found](const QJsonObject&, const QString&) {
        found = true;
        return std::optional<QJsonObject>();
    });
    return found;
}

AiRuleCompileResult compileAiRule(const RuleDefinition& definition) {
    AiRuleCompileResult result;
    const QJsonObject match = QJsonDocument::fromJson(definition.matchJson.toUtf8()).object();
    AiRule rule;

    QJsonObject scanned = match;
    const bool valid = rewriteMatch(&scanned, [&](const QJsonObject& condition,
                                                  const QString& path) {
        const auto fail = [&](const QString& message) {
            result.error = RuleError{path, message};
            return std::optional<QJsonObject>();
        };
        if (condition.size() != 2 || !condition.value(QStringLiteral("value")).isString()) {
            return fail(QStringLiteral("\"ai_matches\" takes a \"value\" and nothing else"));
        }
        const QString text = condition.value(QStringLiteral("value")).toString().simplified();
        if (text.isEmpty()) return fail(QStringLiteral("Describe the articles to match"));
        if (text.size() > kMaxAiDescriptionLength) {
            return fail(QStringLiteral("The description is longer than %1 characters")
                            .arg(kMaxAiDescriptionLength));
        }
        if (!rule.descriptions.contains(text)) rule.descriptions.append(text);
        return std::optional<QJsonObject>(constantCondition(false));
    });
    if (!valid) return result;
    if (rule.descriptions.isEmpty()) {
        result.error = RuleError{QStringLiteral("match"),
                                       QStringLiteral("The rule has no \"ai_matches\" condition")};
        return result;
    }
    if (rule.descriptions.size() > kMaxAiConditionsPerRule) {
        result.error = RuleError{
            QStringLiteral("match"), QStringLiteral("A rule can hold at most %1 descriptions")
                                         .arg(kMaxAiConditionsPerRule)};
        return result;
    }

    const int variantCount = 1 << rule.descriptions.size();
    for (int mask = 0; mask < variantCount; ++mask) {
        QJsonObject variant = match;
        rewriteMatch(&variant, [&](const QJsonObject& condition, const QString&) {
            const qsizetype index = rule.descriptions.indexOf(
                condition.value(QStringLiteral("value")).toString().simplified());
            return std::optional<QJsonObject>(constantCondition((mask >> index) & 1));
        });
        RuleDefinition ordinary = definition;
        ordinary.matchJson =
            QString::fromUtf8(QJsonDocument(variant).toJson(QJsonDocument::Compact));
        const RuleCompileResult compiled = RuleCompiler::compile(ordinary);
        if (!compiled.ok()) {
            result.error = compiled.error;
            return result;
        }
        rule.variants.append(*compiled.rule);
    }
    result.rule = std::move(rule);
    return result;
}

std::optional<RuleError> checkRule(const RuleDefinition& definition) {
    if (usesAiMatch(definition.matchJson)) {
        AiRuleCompileResult result = compileAiRule(definition);
        if (result.rule) return std::nullopt;
        return result.error;
    }
    RuleCompileResult result = RuleCompiler::compile(definition);
    if (result.ok()) return std::nullopt;
    return result.error;
}

}  // namespace tide::core
