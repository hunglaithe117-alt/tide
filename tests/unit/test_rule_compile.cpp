#include <catch2/catch_test_macros.hpp>

#include <QString>

#include "core/rule_compiler.h"

using namespace tide::core;

namespace {

const QString kMatch =
    QStringLiteral(R"({"version":1,"field":"title","op":"contains","value":"a"})");
const QString kAction = QStringLiteral(R"({"version":1,"actions":[{"type":"star"}]})");

RuleCompileResult compile(const QString& match, const QString& action = kAction) {
    RuleDefinition definition;
    definition.matchJson = match;
    definition.actionJson = action;
    return RuleCompiler::compile(definition);
}

struct BadRow {
    const char* json;
    const char* path;
    const char* messagePart;
};

void checkRejected(const RuleCompileResult& result, const BadRow& row) {
    CAPTURE(row.json, result.error.toString().toStdString());
    CHECK_FALSE(result.ok());
    CHECK(result.error.path == QString::fromUtf8(row.path));
    CHECK(result.error.message.contains(QString::fromUtf8(row.messagePart)));
}

// A tree of `depth` nodes from the root to the condition.
QString nested(int depth) {
    QString node = QStringLiteral(R"({"field":"title","op":"contains","value":"a"})");
    for (int i = 1; i < depth; ++i) node = QStringLiteral(R"({"not":%1})").arg(node);
    return QStringLiteral(R"({"version":1,)") + node.mid(1);
}

QString pattern(const QString& regex) {
    return QStringLiteral(R"({"version":1,"field":"title","op":"matches","value":"%1"})")
        .arg(regex);
}

}  // namespace

TEST_CASE("test_bad_match_json_is_rejected_with_its_location", "[rule_compile]") {
    const BadRow rows[] = {
        {"", "match", "Not valid JSON"},
        {"{", "match", "Not valid JSON"},
        {R"({"version":1,"all":[)", "match", "at byte"},
        {"[]", "match", "Expected a JSON object"},
        {R"({"field":"title","op":"contains","value":"a"})", "match.version", "\"version\": 1"},
        {R"({"version":2,"field":"title","op":"contains","value":"a"})", "match.version",
         "\"version\": 1"},
        {R"({"version":1})", "match.field", "Unknown field"},
        {R"({"version":1,"all":[]})", "match.all", "at least one"},
        {R"({"version":1,"any":[]})", "match.any", "at least one"},
        {R"({"version":1,"all":{}})", "match.all", "Expected a list"},
        {R"({"version":1,"not":[]})", "match.not", "Expected a JSON object"},
        {R"({"version":1,"all":[1]})", "match.all[0]", "Expected a JSON object"},
        {R"({"version":1,"all":[{"field":"title","op":"contains","value":"a"}],"any":[]})", "match",
         "exactly one"},
        {R"({"version":1,"all":[],"field":"title"})", "match", "exactly one"},
        {R"({"version":1,"field":"titel","op":"contains","value":"a"})", "match.field",
         "\"titel\""},
        {R"({"version":1,"field":"title","op":"contians","value":"a"})", "match.op",
         "\"contians\""},
        {R"({"version":1,"field":"title","op":"contains","valeu":"a"})", "match", "\"valeu\""},
        {R"({"version":1,"field":"title","op":"contains"})", "match.value", "Expected text"},
        {R"({"version":1,"field":"title","op":"contains","value":5})", "match.value",
         "Expected text"},
        {R"({"version":1,"field":"title","op":"contains","value":""})", "match.value", "empty"},
        {R"({"version":1,"field":"title","op":"contains","value":"a","case_sensitive":1})",
         "match.case_sensitive", "true or false"},
        {R"({"version":1,"field":"title","op":"gt","value":5})", "match.op", "cannot be used"},
        {R"({"version":1,"field":"title","op":"in_domain","value":"a.com"})", "match.op",
         "cannot be used"},
        {R"({"version":1,"field":"word_count","op":"contains","value":"5"})", "match.op",
         "cannot be used"},
        {R"({"version":1,"field":"word_count","op":"gt","value":"5"})", "match.value",
         "whole number"},
        {R"({"version":1,"field":"word_count","op":"gt","value":1.5})", "match.value",
         "whole number"},
        {R"({"version":1,"field":"word_count","op":"lt","value":-1})", "match.value",
         "whole number"},
        {R"({"version":1,"field":"word_count","op":"lt","value":1e300})", "match.value",
         "whole number"},
        {R"({"version":1,"field":"has_enclosure","op":"equals","value":"yes"})", "match.value",
         "true or false"},
        {R"({"version":1,"field":"url","op":"in_domain","value":"https://a.com/"})", "match.value",
         "domain name"},
        {R"({"version":1,"field":"title","op":"matches","value":"(a"})", "match.value",
         "not valid"},
        {R"({"version":1,"all":[{"field":"title","op":"contains","value":"a"},
             {"any":[{"field":"title","op":"nope","value":"a"}]}]})",
         "match.all[1].any[0].op", "\"nope\""},
    };
    for (const BadRow& row : rows) checkRejected(compile(QString::fromUtf8(row.json)), row);
}

TEST_CASE("test_bad_action_json_is_rejected_with_its_location", "[rule_compile]") {
    const BadRow rows[] = {
        {"nonsense", "action", "Not valid JSON"},
        {R"({"actions":[{"type":"star"}]})", "action.version", "\"version\": 1"},
        {R"({"version":1})", "action.actions", "Expected a list"},
        {R"({"version":1,"actions":[]})", "action.actions", "at least one"},
        {R"({"version":1,"actions":[{"type":"star"}],"extra":1})", "action", "\"extra\""},
        {R"({"version":1,"actions":["star"]})", "action.actions[0]", "Expected a JSON object"},
        {R"({"version":1,"actions":[{"type":"delete"}]})", "action.actions[0].type", "\"delete\""},
        {R"({"version":1,"actions":[{"type":"star","argh":"x"}]})", "action.actions[0]",
         "\"argh\""},
        {R"({"version":1,"actions":[{"type":"star","arg":"x"}]})", "action.actions[0].arg",
         "takes no argument"},
        {R"({"version":1,"actions":[{"type":"star"},{"type":"tag"}]})", "action.actions[1].arg",
         "tag name"},
        {R"({"version":1,"actions":[{"type":"tag","arg":"  "}]})", "action.actions[0].arg",
         "tag name"},
        {R"({"version":1,"actions":[{"type":"webhook","arg":"https://hooks.example/s"}]})",
         "action.actions[0].arg", "not its URL"},
    };
    for (const BadRow& row : rows) {
        checkRejected(compile(kMatch, QString::fromUtf8(row.json)), row);
    }
}

TEST_CASE("test_nesting_is_limited_to_eight_levels", "[rule_compile]") {
    CHECK(compile(nested(8)).ok());
    const RuleCompileResult result = compile(nested(9));
    CHECK_FALSE(result.ok());
    CHECK(result.error.message.contains(QStringLiteral("8 levels")));
    CHECK_FALSE(compile(nested(5000)).ok());
}

TEST_CASE("test_pattern_length_is_limited", "[rule_compile]") {
    CHECK(compile(pattern(QString(512, QLatin1Char('a')))).ok());
    const RuleCompileResult result = compile(pattern(QString(513, QLatin1Char('a'))));
    CHECK_FALSE(result.ok());
    CHECK(result.error.path == QStringLiteral("match.value"));
    CHECK(result.error.message.contains(QStringLiteral("512")));
}

TEST_CASE("test_scope_must_agree_with_its_id", "[rule_compile]") {
    RuleDefinition definition;
    definition.matchJson = kMatch;
    definition.actionJson = kAction;
    definition.scope = RuleScope::Folder;
    CHECK(RuleCompiler::compile(definition).error.path == QStringLiteral("scope"));
    definition.scopeId = 4;
    CHECK(RuleCompiler::compile(definition).ok());
    definition.scope = RuleScope::All;
    CHECK(RuleCompiler::compile(definition).error.path == QStringLiteral("scope"));
}

TEST_CASE("test_compiled_rule_keeps_the_stored_columns_and_every_action", "[rule_compile]") {
    RuleDefinition definition;
    definition.id = 42;
    definition.enabled = false;
    definition.position = 3;
    definition.scope = RuleScope::Feed;
    definition.scopeId = 6;
    definition.matchJson = kMatch;
    definition.actionJson = QStringLiteral(
        R"({"version":1,"actions":[{"type":"mark_read"},{"type":"star"},{"type":"tag","arg":" T "},
            {"type":"notify"},{"type":"hide"},{"type":"webhook","arg":"team"},{"type":"stop"}]})");
    const RuleCompileResult result = RuleCompiler::compile(definition);
    REQUIRE(result.ok());
    const CompiledRule& rule = *result.rule;
    CHECK(rule.id == 42);
    CHECK_FALSE(rule.enabled);
    CHECK(rule.position == 3);
    CHECK(rule.scope == RuleScope::Feed);
    CHECK(rule.scopeId == 6);
    CHECK(rule.stop);
    REQUIRE(rule.actions.size() == 7);
    CHECK(rule.actions.at(2).kind == RuleAction::Kind::AddTag);
    CHECK(rule.actions.at(2).arg == QStringLiteral("T"));
    CHECK(rule.actions.at(5).kind == RuleAction::Kind::EnqueueWebhook);
    CHECK(rule.actions.at(5).arg == QStringLiteral("team"));
}
