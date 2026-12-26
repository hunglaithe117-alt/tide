#include "ui/rules/rule_draft.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <limits>
#include <utility>

namespace tide::ui {
namespace {

using core::RuleDefinition;
using core::RuleScope;

constexpr int kMaxImportBytes = 4 * 1024 * 1024;
// Deeper than the compiler accepts, so a rule that is only a little too deep can still be opened
// and repaired, while a hostile file cannot exhaust the stack.
constexpr int kMaxDraftDepth = 32;

QString tr(const char* text) {
    return QCoreApplication::translate("Rules", text);
}

bool isNumeric(const QString& field) {
    return field == QLatin1String("word_count");
}

bool isYesNo(const QString& field) {
    return field == QLatin1String("has_enclosure");
}

// Text that is not a number stays text: the compiler then reports it.
QJsonValue valueToJson(const DraftNode& node) {
    if (isYesNo(node.field)) return node.value == QLatin1String("true");
    if (isNumeric(node.field)) {
        bool ok = false;
        const qint64 number = node.value.trimmed().toLongLong(&ok);
        if (ok) return number;
    }
    return node.value;
}

QString valueFromJson(const QJsonValue& value) {
    if (value.isBool()) return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (value.isDouble()) return QString::number(value.toInteger());
    return value.toString();
}

using PathMap = QVector<QPair<QString, QVector<int>>>;

// `paths` collects where each draft node ended up in the JSON, in the compiler's notation.
QJsonObject nodeToJson(const DraftNode& node, const QString& path, const QVector<int>& nodePath,
                       PathMap* paths) {
    if (paths != nullptr) paths->append({path, nodePath});

    QJsonObject object;
    if (node.kind == DraftNode::Kind::Condition) {
        if (node.field == kAiField) {
            object.insert(QStringLiteral("op"), kAiField);
        } else {
            object.insert(QStringLiteral("field"), node.field);
            object.insert(QStringLiteral("op"), node.op);
        }
        object.insert(QStringLiteral("value"), valueToJson(node));
        if (node.caseSensitive) object.insert(QStringLiteral("case_sensitive"), true);
        return object;
    }

    const auto child = [&](qsizetype index, const QString& childPath) {
        QVector<int> childNodePath = nodePath;
        childNodePath.append(static_cast<int>(index));
        return nodeToJson(node.children.at(index), childPath, childNodePath, paths);
    };
    const auto list = [&](const QString& listPath) {
        QJsonArray array;
        for (qsizetype index = 0; index < node.children.size(); ++index) {
            array.append(child(index, QStringLiteral("%1[%2]").arg(listPath).arg(index)));
        }
        return array;
    };
    switch (node.kind) {
    case DraftNode::Kind::All:
        object.insert(QStringLiteral("all"), list(path + QStringLiteral(".all")));
        break;
    case DraftNode::Kind::Any:
        object.insert(QStringLiteral("any"), list(path + QStringLiteral(".any")));
        break;
    case DraftNode::Kind::None: {
        const QString inner = path + QStringLiteral(".not");
        if (node.children.size() == 1) {
            object.insert(QStringLiteral("not"), child(0, inner));
        } else {
            object.insert(QStringLiteral("not"),
                          QJsonObject{{QStringLiteral("any"), list(inner + QStringLiteral(".any"))}});
        }
        break;
    }
    case DraftNode::Kind::Condition:
        break;
    }
    return object;
}

std::optional<DraftNode> nodeFromJson(const QJsonValue& value, int depth) {
    if (!value.isObject() || depth > kMaxDraftDepth) return std::nullopt;
    const QJsonObject object = value.toObject();

    const auto readChildren = [&](const QJsonValue& list, DraftNode* node) {
        if (!list.isArray()) return false;
        const QJsonArray array = list.toArray();
        for (const QJsonValue& item : array) {
            auto child = nodeFromJson(item, depth + 1);
            if (!child) return false;
            node->children.append(std::move(*child));
        }
        return true;
    };

    DraftNode node;
    const QJsonValue all = object.value(QStringLiteral("all"));
    const QJsonValue any = object.value(QStringLiteral("any"));
    const QJsonValue negated = object.value(QStringLiteral("not"));
    if (!all.isUndefined()) {
        node.kind = DraftNode::Kind::All;
        if (!readChildren(all, &node)) return std::nullopt;
        return node;
    }
    if (!any.isUndefined()) {
        node.kind = DraftNode::Kind::Any;
        if (!readChildren(any, &node)) return std::nullopt;
        return node;
    }
    if (!negated.isUndefined()) {
        auto inner = nodeFromJson(negated, depth + 1);
        if (!inner) return std::nullopt;
        node.kind = DraftNode::Kind::None;
        // "not any" is what several children of None are written as.
        if (inner->kind == DraftNode::Kind::Any) {
            node.children = inner->children;
        } else {
            node.children = {std::move(*inner)};
        }
        return node;
    }
    node.field = object.value(QStringLiteral("field")).toString();
    node.op = object.value(QStringLiteral("op")).toString();
    node.value = valueFromJson(object.value(QStringLiteral("value")));
    node.caseSensitive = object.value(QStringLiteral("case_sensitive")).toBool();
    // The AI condition reads the whole article and has no field of its own.
    if (node.field.isEmpty() && node.op == kAiField) node.field = kAiField;
    if (node.field.isEmpty()) return std::nullopt;
    return node;
}

QString compact(const QJsonObject& object) {
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

QJsonObject matchToJson(const RuleDraft& draft, PathMap* paths) {
    QJsonObject match = nodeToJson(draft.match, QStringLiteral("match"), {}, paths);
    match.insert(QStringLiteral("version"), 1);
    return match;
}

QJsonObject actionsToJson(const RuleDraft& draft) {
    QJsonArray actions;
    for (const DraftAction& action : draft.actions) {
        QJsonObject object{{QStringLiteral("type"), action.type}};
        if (actionTakesArgument(action.type)) object.insert(QStringLiteral("arg"), action.arg);
        actions.append(object);
    }
    // A rule may only stop later rules, which makes it an exception to them. The compiler wants at
    // least one action, and this is that action's name.
    if (actions.isEmpty() && draft.stop) {
        actions.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("stop")}});
    }
    return {{QStringLiteral("version"), 1}, {QStringLiteral("actions"), actions}};
}

QString scopeName(RuleScope scope) {
    switch (scope) {
    case RuleScope::Folder:
        return QStringLiteral("folder");
    case RuleScope::Feed:
        return QStringLiteral("feed");
    case RuleScope::All:
        break;
    }
    return QStringLiteral("all");
}

// The single id that has this name, or 0.
qint64 idNamed(const QHash<qint64, QString>& names, const QString& name) {
    qint64 id = 0;
    for (auto it = names.begin(); it != names.end(); ++it) {
        if (it.value() != name) continue;
        if (id != 0) return 0;
        id = it.key();
    }
    return id;
}

}  // namespace

bool actionTakesArgument(const QString& type) {
    return type == QLatin1String("tag") || type == QLatin1String("webhook");
}

bool DraftNode::operator==(const DraftNode& other) const {
    if (kind != other.kind) return false;
    if (kind != Kind::Condition) return children == other.children;
    return field == other.field && op == other.op && value == other.value
        && caseSensitive == other.caseSensitive;
}

DraftNode DraftNode::group(Kind kind, QVector<DraftNode> children) {
    DraftNode node;
    node.kind = kind;
    node.children = std::move(children);
    return node;
}

DraftNode DraftNode::condition(const QString& field, const QString& op, const QString& value,
                               bool caseSensitive) {
    DraftNode node;
    node.field = field;
    node.op = op;
    node.value = value;
    node.caseSensitive = caseSensitive;
    return node;
}

RuleDefinition RuleDraft::toDefinition() const {
    RuleDefinition definition;
    definition.id = id;
    definition.enabled = enabled;
    definition.scope = scope;
    definition.scopeId = scope == RuleScope::All ? 0 : scopeId;
    definition.stop = stop;
    definition.position = position;
    definition.matchJson = compact(matchToJson(*this, nullptr));
    definition.actionJson = compact(actionsToJson(*this));
    return definition;
}

std::optional<RuleDraft> RuleDraft::fromDefinition(const RuleDefinition& definition,
                                                   const QString& name) {
    const QJsonDocument match = QJsonDocument::fromJson(definition.matchJson.toUtf8());
    const QJsonDocument action = QJsonDocument::fromJson(definition.actionJson.toUtf8());
    if (!match.isObject() || !action.isObject()) return std::nullopt;

    RuleDraft draft;
    draft.id = definition.id;
    draft.name = name;
    draft.enabled = definition.enabled;
    draft.scope = definition.scope;
    draft.scopeId = definition.scopeId;
    draft.stop = definition.stop;
    draft.position = definition.position;

    auto root = nodeFromJson(match.object(), 1);
    if (!root) return std::nullopt;
    // The editor always starts with a group; one bare condition means the same inside "all".
    draft.match = root->kind == DraftNode::Kind::Condition
                      ? DraftNode::group(DraftNode::Kind::All, {std::move(*root)})
                      : std::move(*root);

    const QJsonArray actions = action.object().value(QStringLiteral("actions")).toArray();
    for (const QJsonValue& item : actions) {
        const QJsonObject object = item.toObject();
        // Stopping is a property of the whole rule here.
        if (object.value(QStringLiteral("type")) == QLatin1String("stop")) {
            draft.stop = true;
            continue;
        }
        draft.actions.append({object.value(QStringLiteral("type")).toString(),
                              object.value(QStringLiteral("arg")).toString()});
    }
    return draft;
}

DraftErrorPlace locateError(const RuleDraft& draft, const core::RuleError& error) {
    DraftErrorPlace place;
    if (error.path.startsWith(QLatin1String("action"))) {
        place.area = DraftErrorPlace::Area::Action;
        const qsizetype open = error.path.indexOf(QLatin1Char('['));
        const qsizetype close = error.path.indexOf(QLatin1Char(']'), open);
        bool ok = false;
        const int index = error.path.mid(open + 1, close - open - 1).toInt(&ok);
        if (open >= 0 && ok) place.actionIndex = index;
        return place;
    }
    if (!error.path.startsWith(QLatin1String("match"))) return place;

    place.area = DraftErrorPlace::Area::Condition;
    PathMap paths;
    matchToJson(draft, &paths);
    qsizetype best = 0;
    for (const auto& [path, nodePath] : std::as_const(paths)) {
        if (path.size() <= best || !error.path.startsWith(path)) continue;
        best = path.size();
        place.nodePath = nodePath;
    }
    return place;
}

QByteArray exportRules(const QVector<RuleDraft>& rules, const RuleScopeNames& names) {
    QJsonArray list;
    for (const RuleDraft& rule : rules) {
        QJsonObject object{
            {QStringLiteral("name"), rule.name},
            {QStringLiteral("enabled"), rule.enabled},
            {QStringLiteral("scope"), scopeName(rule.scope)},
            {QStringLiteral("stop"), rule.stop},
            {QStringLiteral("match"), matchToJson(rule, nullptr)},
            {QStringLiteral("action"), actionsToJson(rule)},
        };
        if (rule.scope == RuleScope::Folder) {
            object.insert(QStringLiteral("folder"), names.folders.value(rule.scopeId));
        } else if (rule.scope == RuleScope::Feed) {
            object.insert(QStringLiteral("feed_url"), names.feedUrls.value(rule.scopeId));
        }
        list.append(object);
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("tide_rules"), 1},
                                     {QStringLiteral("rules"), list}})
        .toJson(QJsonDocument::Indented);
}

RuleImport importRules(const QByteArray& json, const RuleScopeNames& names) {
    RuleImport result;
    if (json.size() > kMaxImportBytes) {
        result.error = tr("This file is too large to be a list of rules.");
        return result;
    }
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    const QJsonValue rules = root.value(QStringLiteral("rules"));
    if (root.value(QStringLiteral("tide_rules")).toInt() != 1 || !rules.isArray()) {
        result.error = tr("This file does not contain Tide rules.");
        return result;
    }

    const QJsonArray list = rules.toArray();
    for (const QJsonValue& item : list) {
        const QJsonObject object = item.toObject();
        QString name = object.value(QStringLiteral("name")).toString().trimmed();
        if (name.isEmpty()) name = tr("Untitled rule");

        RuleDefinition definition;
        definition.enabled = object.value(QStringLiteral("enabled")).toBool(true);
        definition.stop = object.value(QStringLiteral("stop")).toBool();
        definition.matchJson = compact(object.value(QStringLiteral("match")).toObject());
        definition.actionJson = compact(object.value(QStringLiteral("action")).toObject());

        const QString scope = object.value(QStringLiteral("scope")).toString();
        if (scope == QLatin1String("folder")) {
            definition.scope = RuleScope::Folder;
            const QString folder = object.value(QStringLiteral("folder")).toString();
            definition.scopeId = idNamed(names.folders, folder);
            if (definition.scopeId == 0) {
                result.problems
                    << tr("%1: there is no single folder named \"%2\".").arg(name, folder.left(80));
                continue;
            }
        } else if (scope == QLatin1String("feed")) {
            definition.scope = RuleScope::Feed;
            const QString url = object.value(QStringLiteral("feed_url")).toString();
            definition.scopeId = idNamed(names.feedUrls, url);
            if (definition.scopeId == 0) {
                result.problems << tr("%1: you do not subscribe to its feed.").arg(name);
                continue;
            }
        } else if (scope != QLatin1String("all")) {
            result.problems << tr("%1: it does not say which feeds it applies to.").arg(name);
            continue;
        }

        if (const std::optional<core::RuleError> problem = core::checkRule(definition)) {
            result.problems << QStringLiteral("%1: %2").arg(name, problem->message);
            continue;
        }
        if (auto draft = RuleDraft::fromDefinition(definition, name)) {
            result.rules.append(std::move(*draft));
        }
    }
    return result;
}

}  // namespace tide::ui
