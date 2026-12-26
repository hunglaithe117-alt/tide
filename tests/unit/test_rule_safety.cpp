// Behaviour under patterns and texts chosen to be expensive or malformed.
#include <catch2/catch_test_macros.hpp>

#include <QElapsedTimer>
#include <QString>

#include "core/rule_engine.h"

using namespace tide;
using namespace tide::core;

namespace {

CompiledRule rule(const QString& match, qint64 id = 1) {
    RuleDefinition definition;
    definition.id = id;
    definition.matchJson = match;
    definition.actionJson = QStringLiteral(R"({"version":1,"actions":[{"type":"star"}]})");
    const RuleCompileResult result = RuleCompiler::compile(definition);
    INFO(result.error.toString().toStdString());
    REQUIRE(result.ok());
    return *result.rule;
}

QString pattern(const char* regex) {
    return QStringLiteral(R"({"version":1,"field":"content","op":"matches","value":"%1"})")
        .arg(QString::fromLatin1(regex));
}

bool matchesText(const QString& match, const QString& content) {
    return RuleEngine::evaluate({}, RuleArticleText{content, 1}, {}, {rule(match)}).star;
}

}  // namespace

TEST_CASE("test_catastrophic_pattern_is_cut_off_quickly", "[rule_safety]") {
    // 2^26 ways to split the run of a's: well past the backtracking limit.
    const QString payload = QString(26, QLatin1Char('a')) + QLatin1Char('!');
    QElapsedTimer timer;
    timer.start();
    const RuleOutcome outcome =
        RuleEngine::evaluate({}, RuleArticleText{payload, 1}, {}, {rule(pattern("(a+)+$"))});
    CHECK(timer.elapsed() < 2000);
    CHECK_FALSE(outcome.star);
    CHECK(outcome.matchedRuleIds.isEmpty());
}

TEST_CASE("test_a_slow_rule_is_reported_and_still_decides", "[rule_safety]") {
    // The backtracking limit applies per starting position, so a pattern that stays just under it
    // at each of 32k positions runs to completion, slowly. 10k steps x 32k positions here.
    const QString text(kRuleRegexSubjectLimit, QLatin1Char('a'));
    const QVector<CompiledRule> rules{rule(pattern("a{0,100}a{0,100}[bc]|a$"), 77),
                                      rule(pattern("^a"), 78)};
    QVector<qint64> slow;
    const RuleOutcome outcome = RuleEngine::evaluate({}, RuleArticleText{text, 1}, {}, rules,
                                                     [&slow](qint64 id, qint64 ms) {
                                                         CHECK(ms > kSlowRuleMs);
                                                         slow.append(id);
                                                     });
    CHECK(slow == QVector<qint64>{77});
    CHECK(outcome.matchedRuleIds == QVector<qint64>{77, 78});
}

TEST_CASE("test_an_aborted_pattern_never_matches_even_when_negated", "[rule_safety]") {
    const QString payload = QString(40, QLatin1Char('a')) + QLatin1Char('!');
    CHECK_FALSE(matchesText(
        QStringLiteral(
            R"({"version":1,"not":{"field":"content","op":"matches","value":"(a+)+$"}})"),
        payload));
}

TEST_CASE("test_fast_rules_are_not_reported", "[rule_safety]") {
    int reports = 0;
    RuleEngine::evaluate({}, RuleArticleText{QStringLiteral("aaa"), 1}, {}, {rule(pattern("^a+$"))},
                         [&reports](qint64, qint64) { ++reports; });
    CHECK(reports == 0);
}

TEST_CASE("test_patterns_see_only_the_start_of_a_long_text", "[rule_safety]") {
    const QString needle = QStringLiteral("needle");
    const QString inside =
        QString(kRuleRegexSubjectLimit - needle.size(), QLatin1Char('x')) + needle;
    CHECK(matchesText(pattern("needle"), inside));
    CHECK_FALSE(matchesText(pattern("needle"), QLatin1Char('x') + inside));
    // Linear operators are not truncated.
    CHECK(matchesText(
        QStringLiteral(R"({"version":1,"field":"content","op":"contains","value":"needle"})"),
        QLatin1Char('x') + inside));
}

TEST_CASE("test_the_text_limit_never_splits_a_surrogate_pair", "[rule_safety]") {
    // An emoji straddles the limit. A lone half would make the whole match fail.
    const QString text = QString(kRuleRegexSubjectLimit - 1, QLatin1Char('x')) +
                         QString::fromUcs4(U"\U0001F600") + QStringLiteral("tail");
    CHECK(matchesText(pattern("^xx"), text));
}
