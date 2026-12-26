#include <catch2/catch_test_macros.hpp>

#include <QString>
#include <QUrl>

#include "core/rule_engine.h"

using namespace tide;
using namespace tide::core;

namespace {

const QString kStar = QStringLiteral(R"({"version":1,"actions":[{"type":"star"}]})");

CompiledRule compiled(const QString& match, const QString& action = kStar, qint64 id = 1,
                      int position = 0) {
    RuleDefinition definition;
    definition.id = id;
    definition.position = position;
    definition.matchJson = match;
    definition.actionJson = action;
    const RuleCompileResult result = RuleCompiler::compile(definition);
    INFO(result.error.toString().toStdString());
    REQUIRE(result.ok());
    return *result.rule;
}

// Wraps the text of a node, without its braces, into a full match document.
QString root(const char* node) {
    return QStringLiteral(R"({"version":1,%1})").arg(QString::fromUtf8(node));
}

struct Article {
    ParsedItem item;
    RuleArticleText text;
};

Article release() {
    Article article;
    article.item.title = QStringLiteral("Tide Release 2.1");
    article.item.author = QStringLiteral("Core Team");
    article.item.url = QUrl(QStringLiteral("https://blog.example.com/posts/Tide?id=7"));
    article.item.enclosures.append(ParsedEnclosure{});
    article.text.plainText = QStringLiteral("Version v2.1 ships today. Tiếng Việt works.");
    article.text.wordCount = 120;
    return article;
}

RuleEvaluationContext context() {
    RuleEvaluationContext ctx;
    ctx.feedId = 7;
    ctx.ancestorFolderIds = {10, 11};
    ctx.feedUrlHost = QStringLiteral("feeds.example.net");
    return ctx;
}

bool matches(const QString& match, const Article& article = release()) {
    return RuleEngine::evaluate(article.item, article.text, context(), {compiled(match)}).star;
}

}  // namespace

TEST_CASE("test_every_field_and_operator_pair", "[rule_engine]") {
    struct Row {
        const char* node;
        bool expected;
    };
    const Row rows[] = {
        {R"("field":"title","op":"contains","value":"release")", true},
        {R"("field":"title","op":"contains","value":"beta")", false},
        {R"("field":"title","op":"contains","value":"release","case_sensitive":true)", false},
        {R"("field":"title","op":"contains","value":"Release","case_sensitive":true)", true},
        {R"("field":"title","op":"not_contains","value":"beta")", true},
        {R"("field":"title","op":"not_contains","value":"release")", false},
        {R"("field":"title","op":"equals","value":"tide release 2.1")", true},
        {R"("field":"title","op":"equals","value":"tide release")", false},
        {R"("field":"title","op":"starts_with","value":"tide")", true},
        {R"("field":"title","op":"starts_with","value":"release")", false},
        {R"("field":"title","op":"ends_with","value":"2.1")", true},
        {R"("field":"title","op":"ends_with","value":"2")", false},
        {R"("field":"title","op":"matches","value":"\\d+\\.\\d+$")", true},
        {R"("field":"title","op":"matches","value":"^\\d")", false},
        {R"("field":"title","op":"matches","value":"tide")", true},
        {R"("field":"title","op":"matches","value":"tide","case_sensitive":true)", false},

        {R"("field":"content","op":"contains","value":"SHIPS")", true},
        {R"("field":"content","op":"contains","value":"sinks")", false},
        {R"("field":"content","op":"contains","value":"tiếng việt")", true},
        {R"("field":"content","op":"not_contains","value":"sinks")", true},
        {R"("field":"content","op":"not_contains","value":"ships")", false},
        {R"("field":"content","op":"equals","value":"Version")", false},
        {R"("field":"content","op":"equals",
             "value":"Version v2.1 ships today. Tiếng Việt works.")",
         true},
        {R"("field":"content","op":"starts_with","value":"version")", true},
        {R"("field":"content","op":"starts_with","value":"ships")", false},
        {R"("field":"content","op":"ends_with","value":"works.")", true},
        {R"("field":"content","op":"ends_with","value":"today")", false},
        {R"("field":"content","op":"matches","value":"\\bv?\\d+\\.\\d+")", true},
        {R"("field":"content","op":"matches","value":"\\bv9\\b")", false},
        // \w covers accented letters.
        {R"("field":"content","op":"matches","value":"^.*\\bti\\w+ vi\\w+ works")", true},

        {R"("field":"author","op":"contains","value":"core")", true},
        {R"("field":"author","op":"contains","value":"guest")", false},
        {R"("field":"author","op":"not_contains","value":"guest")", true},
        {R"("field":"author","op":"not_contains","value":"team")", false},
        {R"("field":"author","op":"equals","value":"Core Team")", true},
        {R"("field":"author","op":"equals","value":"")", false},
        {R"("field":"author","op":"starts_with","value":"core")", true},
        {R"("field":"author","op":"starts_with","value":"team")", false},
        {R"("field":"author","op":"ends_with","value":"team")", true},
        {R"("field":"author","op":"ends_with","value":"core")", false},
        {R"("field":"author","op":"matches","value":"^core\\s")", true},
        {R"("field":"author","op":"matches","value":"^team")", false},

        {R"("field":"url","op":"contains","value":"/posts/")", true},
        {R"("field":"url","op":"contains","value":"/news/")", false},
        {R"("field":"url","op":"not_contains","value":"/news/")", true},
        {R"("field":"url","op":"not_contains","value":"/posts/")", false},
        {R"("field":"url","op":"equals","value":"https://blog.example.com/posts/Tide?id=7")", true},
        {R"("field":"url","op":"equals","value":"https://blog.example.com/")", false},
        {R"("field":"url","op":"starts_with","value":"https://blog.")", true},
        {R"("field":"url","op":"starts_with","value":"http://")", false},
        {R"("field":"url","op":"ends_with","value":"id=7")", true},
        {R"("field":"url","op":"ends_with","value":"id=8")", false},
        {R"("field":"url","op":"matches","value":"id=\\d$")", true},
        {R"("field":"url","op":"matches","value":"id=\\d\\d")", false},
        {R"("field":"url","op":"in_domain","value":"example.com")", true},
        {R"("field":"url","op":"in_domain","value":"BLOG.example.com")", true},
        {R"("field":"url","op":"in_domain","value":"ads.example.com")", false},
        {R"("field":"url","op":"in_domain","value":"ample.com")", false},

        {R"("field":"domain","op":"contains","value":"example")", true},
        {R"("field":"domain","op":"contains","value":"posts")", false},
        {R"("field":"domain","op":"not_contains","value":"posts")", true},
        {R"("field":"domain","op":"not_contains","value":"blog")", false},
        {R"("field":"domain","op":"equals","value":"blog.example.com")", true},
        {R"("field":"domain","op":"equals","value":"example.com")", false},
        {R"("field":"domain","op":"starts_with","value":"blog.")", true},
        {R"("field":"domain","op":"starts_with","value":"example")", false},
        {R"("field":"domain","op":"ends_with","value":".com")", true},
        {R"("field":"domain","op":"ends_with","value":".org")", false},
        {R"("field":"domain","op":"matches","value":"^blog\\.")", true},
        {R"("field":"domain","op":"matches","value":"^\\.")", false},
        {R"("field":"domain","op":"in_domain","value":"example.com")", true},
        {R"("field":"domain","op":"in_domain","value":"example.org")", false},

        {R"("field":"has_enclosure","op":"equals","value":true)", true},
        {R"("field":"has_enclosure","op":"equals","value":false)", false},

        {R"("field":"word_count","op":"gt","value":119)", true},
        {R"("field":"word_count","op":"gt","value":120)", false},
        {R"("field":"word_count","op":"lt","value":121)", true},
        {R"("field":"word_count","op":"lt","value":120)", false},
        {R"("field":"word_count","op":"equals","value":120)", true},
        {R"("field":"word_count","op":"equals","value":12)", false},
    };
    STATIC_REQUIRE(std::size(rows) >= 60);
    for (const Row& row : rows) {
        CAPTURE(row.node);
        CHECK(matches(root(row.node)) == row.expected);
    }
}

TEST_CASE("test_groups_follow_their_truth_tables", "[rule_engine]") {
    const QString yes = QStringLiteral(R"({"field":"word_count","op":"gt","value":1})");
    const QString no = QStringLiteral(R"({"field":"word_count","op":"lt","value":1})");
    for (const bool a : {false, true}) {
        CHECK(matches(QStringLiteral(R"({"version":1,"not":%1})").arg(a ? yes : no)) == !a);
        for (const bool b : {false, true}) {
            CAPTURE(a, b);
            const QString pair = QStringLiteral("[%1,%2]").arg(a ? yes : no, b ? yes : no);
            CHECK(matches(QStringLiteral(R"({"version":1,"all":%1})").arg(pair)) == (a && b));
            CHECK(matches(QStringLiteral(R"({"version":1,"any":%1})").arg(pair)) == (a || b));
            CHECK(matches(QStringLiteral(R"({"version":1,"not":{"all":%1}})").arg(pair)) ==
                  !(a && b));
            CHECK(matches(QStringLiteral(R"({"version":1,"not":{"any":%1}})").arg(pair)) ==
                  !(a || b));
        }
    }
}

TEST_CASE("test_nested_tree_from_the_grammar_example", "[rule_engine]") {
    const QString rule = QStringLiteral(R"({"version":1,"all":[
        {"field":"title","op":"contains","value":"release","case_sensitive":false},
        {"any":[{"field":"content","op":"matches","value":"\\bv?\\d+\\.\\d+"},
                {"field":"author","op":"equals","value":"Core Team"}]},
        {"not":{"field":"url","op":"in_domain","value":"ads.example.com"}}]})");
    CHECK(matches(rule));

    Article ad = release();
    ad.item.url = QUrl(QStringLiteral("https://x.ads.example.com/1"));
    CHECK_FALSE(matches(rule, ad));

    Article neither = release();
    neither.item.author = QStringLiteral("Guest");
    neither.text.plainText = QStringLiteral("No version here");
    CHECK_FALSE(matches(rule, neither));
}

TEST_CASE("test_accents_compare_equal_in_either_normal_form", "[rule_engine]") {
    Article article = release();
    article.item.title = QStringLiteral("Tin Việt Nam").normalized(QString::NormalizationForm_D);
    CHECK(matches(root(R"("field":"title","op":"contains","value":"việt")"), article));
}

TEST_CASE("test_domain_of_an_article_without_a_link_is_the_feed_host", "[rule_engine]") {
    Article article = release();
    article.item.url = QUrl();
    CHECK(matches(root(R"("field":"domain","op":"in_domain","value":"example.net")"), article));
    CHECK_FALSE(matches(root(R"("field":"url","op":"in_domain","value":"example.net")"), article));
}

TEST_CASE("test_domain_matching_handles_idn_and_trailing_dots", "[rule_engine]") {
    Article article = release();
    article.item.url = QUrl(QStringLiteral("https://www.bücher.example/x"));
    CHECK(matches(root(R"("field":"url","op":"in_domain","value":"bücher.example")"), article));
    CHECK(matches(root(R"("field":"domain","op":"in_domain","value":"xn--bcher-kva.example")"),
                  article));
    article.item.url = QUrl(QStringLiteral("https://ads.example.com./x"));
    CHECK(matches(root(R"("field":"url","op":"in_domain","value":"example.com")"), article));
}

TEST_CASE("test_empty_article_fields_do_not_match_or_crash", "[rule_engine]") {
    const Article empty;
    CHECK(matches(root(R"("field":"author","op":"equals","value":"")"), empty));
    CHECK_FALSE(matches(root(R"("field":"title","op":"contains","value":"a")"), empty));
    CHECK_FALSE(matches(root(R"("field":"content","op":"matches","value":".")"), empty));
    CHECK(matches(root(R"("field":"has_enclosure","op":"equals","value":false)"), empty));
}

TEST_CASE("test_rules_run_by_position_then_id_whatever_the_input_order", "[rule_engine]") {
    const QString always = root(R"("field":"word_count","op":"gt","value":0)");
    const Article article = release();
    const QVector<CompiledRule> rules{compiled(always, kStar, 9, 2), compiled(always, kStar, 5, 1),
                                      compiled(always, kStar, 3, 1), compiled(always, kStar, 8, 0)};
    const RuleOutcome outcome = RuleEngine::evaluate(article.item, article.text, context(), rules);
    CHECK(outcome.matchedRuleIds == QVector<qint64>{8, 3, 5, 9});
}

TEST_CASE("test_stop_halts_only_when_its_rule_matches", "[rule_engine]") {
    const QString always = root(R"("field":"word_count","op":"gt","value":0)");
    const QString never = root(R"("field":"word_count","op":"lt","value":1)");
    const QString hide = QStringLiteral(R"({"version":1,"actions":[{"type":"hide"}]})");
    const Article article = release();

    CompiledRule flagged = compiled(always, kStar, 1, 0);
    flagged.stop = true;
    RuleOutcome outcome = RuleEngine::evaluate(article.item, article.text, context(),
                                               {flagged, compiled(always, hide, 2, 1)});
    CHECK(outcome.star);
    CHECK_FALSE(outcome.hide);
    CHECK(outcome.matchedRuleIds == QVector<qint64>{1});

    const QString stopFirst =
        QStringLiteral(R"({"version":1,"actions":[{"type":"stop"},{"type":"star"}]})");
    outcome =
        RuleEngine::evaluate(article.item, article.text, context(),
                             {compiled(always, stopFirst, 1, 0), compiled(always, hide, 2, 1)});
    CHECK(outcome.star);  // The rest of the stopping rule still applies.
    CHECK_FALSE(outcome.hide);

    outcome =
        RuleEngine::evaluate(article.item, article.text, context(),
                             {compiled(never, stopFirst, 1, 0), compiled(always, hide, 2, 1)});
    CHECK_FALSE(outcome.star);
    CHECK(outcome.hide);
}

TEST_CASE("test_scope_and_enabled_select_the_rules", "[rule_engine]") {
    const Article article = release();
    CompiledRule rule = compiled(root(R"("field":"word_count","op":"gt","value":0)"));
    const auto runs = [&](RuleScope scope, qint64 scopeId) {
        rule.scope = scope;
        rule.scopeId = scopeId;
        return RuleEngine::evaluate(article.item, article.text, context(), {rule}).star;
    };
    CHECK(runs(RuleScope::All, 0));
    CHECK(runs(RuleScope::Feed, 7));
    CHECK_FALSE(runs(RuleScope::Feed, 8));
    CHECK(runs(RuleScope::Folder, 10));
    CHECK(runs(RuleScope::Folder, 11));       // A parent of the feed's folder.
    CHECK_FALSE(runs(RuleScope::Folder, 7));  // The feed's id is not a folder id.
    CHECK_FALSE(runs(RuleScope::Feed, 10));
    rule.enabled = false;
    CHECK_FALSE(runs(RuleScope::All, 0));
}

TEST_CASE("test_outcome_merges_the_actions_of_every_match", "[rule_engine]") {
    const QString always = root(R"("field":"word_count","op":"gt","value":0)");
    const QString first = QStringLiteral(
        R"({"version":1,"actions":[{"type":"mark_read"},{"type":"tag","arg":"News"},
            {"type":"webhook","arg":"team"},{"type":"webhook","arg":"home"}]})");
    const QString second = QStringLiteral(
        R"({"version":1,"actions":[{"type":"notify"},{"type":"hide"},{"type":"tag","arg":"News"},
            {"type":"tag","arg":"Tech"},{"type":"webhook","arg":"home"},
            {"type":"webhook","arg":"alpha"}]})");
    const Article article = release();
    const QVector<CompiledRule> rules{compiled(always, first, 1, 0),
                                      compiled(always, second, 2, 1)};
    const RuleOutcome outcome = RuleEngine::evaluate(article.item, article.text, context(), rules);
    CHECK(outcome.markRead);
    CHECK(outcome.notify);
    CHECK(outcome.hide);
    CHECK_FALSE(outcome.star);
    CHECK(outcome.tagsToAdd == QSet<QString>{QStringLiteral("News"), QStringLiteral("Tech")});
    CHECK(outcome.webhookTargetKeys == QVector<QString>{QStringLiteral("team"),
                                                        QStringLiteral("home"),
                                                        QStringLiteral("alpha")});

    const RuleOutcome again = RuleEngine::evaluate(article.item, article.text, context(), rules);
    CHECK(again.markRead == outcome.markRead);
    CHECK(again.star == outcome.star);
    CHECK(again.hide == outcome.hide);
    CHECK(again.notify == outcome.notify);
    CHECK(again.tagsToAdd == outcome.tagsToAdd);
    CHECK(again.webhookTargetKeys == outcome.webhookTargetKeys);
    CHECK(again.matchedRuleIds == outcome.matchedRuleIds);
}
