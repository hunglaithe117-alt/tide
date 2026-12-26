// AI rules against a local chat endpoint: saving them, asking the model only when it matters,
// applying the answer, the daily limit and bad replies.
#include "core/ready_future.h"
#include <catch2/catch_test_macros.hpp>

#include <QDate>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "integration/area_helpers.h"
#include "net/http_fetcher.h"
#include "services/ai_rules.h"
#include "services/ai_service.h"
#include "storage/repositories/rule_repository.h"

namespace tide {
namespace {

using services::AiRuleHit;
using services::AiRules;
using test::scalar;

const QByteArray kChat = "/v1/chat/completions";
const QString kStar = QStringLiteral(R"({"version":1,"actions":[{"type":"star"}]})");

QString aiMatch(const QString& description) {
    return QStringLiteral(R"({"version":1,"op":"ai_matches","value":"%1"})").arg(description);
}

test::ScriptedRoute reply(const QString& content) {
    const QJsonObject body{
        {QStringLiteral("choices"),
         QJsonArray{QJsonObject{
             {QStringLiteral("message"),
              QJsonObject{{QStringLiteral("content"), content}}}}}}};
    test::ScriptedRoute route;
    route.respond(200, QJsonDocument(body).toJson(), "application/json");
    return route;
}

core::RuleDefinition definition(const QString& match, const QString& actions = kStar) {
    core::RuleDefinition out;
    out.matchJson = match;
    out.actionJson = actions;
    return out;
}

struct Harness {
    test::StorageFixture storage;
    test::LocalHttpFixture http;
    net::HttpFetcher fetcher{test::fixtureOptions()};
    test::NoKeychain keychain;
    services::AiService ai{storage.engine(), fetcher, storage.settings(), keychain};
    qint64 feedId = storage.addFeed(test::feedNamed(QStringLiteral("a")));
    QVector<AiRuleHit> applied;
    bool applyWorks = true;
    QDate today{2026, 6, 1};
    std::unique_ptr<AiRules> rules;
    int next = 0;

    Harness() {
        set("ai.base_url", http.url("/v1").toString());
        set("ai.model", QStringLiteral("local-model"));
        set("ai.enabled", true);
    }

    void set(const char* key, const QVariant& value) {
        REQUIRE(storage.settings().set(QString::fromLatin1(key), value));
    }

    void start(int retryDelayMs = 20) {
        AiRules::Options options;
        options.startDelayMs = 0;
        options.retryDelayMs = retryDelayMs;
        options.today = [this] { return today; };
        rules = std::make_unique<AiRules>(
            storage.engine(), storage.settings(), ai,
            [this](QVector<AiRuleHit> hits) {
                if (applyWorks) applied += hits;
                return core::makeReadyFuture(applyWorks);
            },
            options);
        REQUIRE(test::waitFor([this] { return cursor() >= 0; }, 5'000 * test::kTimeScale));
    }

    void addRule(const QString& match, bool stop = false) {
        const bool saved = storage.run([&](storage::StorageContext& context) {
            storage::StoredRule rule;
            rule.name = QStringLiteral("ai");
            rule.definition = definition(match);
            rule.definition.stop = stop;
            qint64 id = 0;
            const auto failure = storage::RuleRepository(context.db).insert(rule, &id);
            return !failure;
        });
        REQUIRE(saved);
    }

    qint64 add(const QString& title) {
        return test::addArticle(storage, feedId,
                                test::article(QStringLiteral("g%1").arg(++next), title));
    }

    void commit(const QVector<qint64>& ids) {
        services::PostIngestEvent event;
        event.insertedIds = ids;
        rules->articlesCommitted(event);
    }

    qint64 cursor() {
        const QJsonObject state = QJsonDocument::fromJson(
                                      storage.settings()
                                          .value(QStringLiteral("ai.rules_state"))
                                          .toString()
                                          .toUtf8())
                                      .object();
        return state.value(QStringLiteral("cursor")).toInteger(-1);
    }

    bool reaches(qint64 id) {
        return test::waitFor([&] { return cursor() == id; }, 10'000 * test::kTimeScale);
    }

    QVector<qint64> appliedIds() const {
        QVector<qint64> ids;
        for (const AiRuleHit& hit : applied) ids.append(hit.articleId);
        return ids;
    }

    QByteArray lastPrompt() const { return http.requests().last().body; }
};

}  // namespace

TEST_CASE("AI rules compile to one ordinary rule per answer combination", "[ai_rules]") {
    CHECK(services::usesAiMatch(aiMatch(QStringLiteral("cats"))));
    CHECK(services::usesAiMatch(QStringLiteral(
        R"({"version":1,"all":[{"not":{"op":"ai_matches","value":"x"}}]})")));
    CHECK_FALSE(services::usesAiMatch(
        QStringLiteral(R"({"version":1,"field":"title","op":"contains","value":"ai_matches"})")));
    CHECK_FALSE(services::usesAiMatch(QStringLiteral("not json")));

    const auto two = services::compileAiRule(definition(QStringLiteral(
        R"({"version":1,"any":[{"op":"ai_matches","value":" cats "},
            {"op":"ai_matches","value":"dogs"},{"op":"ai_matches","value":"cats"}]})")));
    REQUIRE(two.rule);
    CHECK(two.rule->descriptions == QStringList{QStringLiteral("cats"), QStringLiteral("dogs")});
    CHECK(two.rule->variants.size() == 4);

    const QStringList bad{
        aiMatch(QStringLiteral("   ")),
        aiMatch(QStringLiteral("x").repeated(services::kMaxAiDescriptionLength + 1)),
        QStringLiteral(R"({"version":1,"op":"ai_matches","value":3})"),
        QStringLiteral(R"({"version":1,"op":"ai_matches","value":"a","field":"title"})"),
        QStringLiteral(R"({"version":1,"field":"title","op":"contains","value":"a"})"),
        QStringLiteral(R"({"version":1,"any":[{"op":"ai_matches","value":"1"},
            {"op":"ai_matches","value":"2"},{"op":"ai_matches","value":"3"},
            {"op":"ai_matches","value":"4"},{"op":"ai_matches","value":"5"}]})")};
    for (const QString& match : bad) {
        INFO(match.toStdString());
        const auto result = services::compileAiRule(definition(match));
        CHECK_FALSE(result.rule);
        CHECK_FALSE(result.error.message.isEmpty());
    }
}

TEST_CASE("The rule table takes valid AI rules and refuses broken ones", "[ai_rules]") {
    test::StorageFixture fixture;
    const auto save = [&](const core::RuleDefinition& rule) {
        return fixture.run([&](storage::StorageContext& context) {
            storage::RuleRepository repository(context.db);
            storage::StoredRule stored;
            stored.name = QStringLiteral("r");
            stored.definition = rule;
            qint64 id = 0;
            if (const auto failure = repository.insert(stored, &id)) return failure->message;
            stored.definition.id = id;
            if (const auto failure = repository.update(stored)) return failure->message;
            return QString();
        });
    };
    CHECK(save(definition(aiMatch(QStringLiteral("layoffs in tech")))).isEmpty());
    CHECK_FALSE(save(definition(aiMatch(QString()))).isEmpty());
    CHECK_FALSE(save(definition(aiMatch(QStringLiteral("x")),
                                QStringLiteral(R"({"version":1,"actions":[]})")))
                    .isEmpty());
}

TEST_CASE("AI rules ask about new articles and apply the model's answer", "[ai_rules]") {
    Harness h;
    h.addRule(aiMatch(QStringLiteral("articles about cats")));
    h.add(QStringLiteral("Old post"));
    h.start();
    CHECK(h.cursor() == 1);  // The back catalogue is not sent.

    h.http.route(kChat, reply(QStringLiteral(R"({"matches": [[2, 1]]})")));
    const qint64 dog = h.add(QStringLiteral("Dog news"));
    const qint64 cat = h.add(QStringLiteral("Cat news"));
    h.commit({dog, cat});

    REQUIRE(h.reaches(cat));
    CHECK(h.appliedIds() == QVector<qint64>{cat});
    CHECK(h.applied.value(0).outcome.star);
    CHECK(h.http.hits(kChat) == 1);
    CHECK(h.lastPrompt().contains("articles about cats"));
    CHECK(h.lastPrompt().contains("Dog news"));
    CHECK_FALSE(h.lastPrompt().contains("Old post"));
    CHECK(h.rules->status().callsToday == 1);
    CHECK(h.rules->status().lastError.isEmpty());
}

TEST_CASE("AI rules ask only when the answer can change something", "[ai_rules]") {
    Harness h;
    h.addRule(QStringLiteral(R"({"version":1,"all":[{"field":"title","op":"contains",
        "value":"apple"},{"op":"ai_matches","value":"about fruit"}]})"));
    h.start();

    const qint64 other = h.add(QStringLiteral("Weather"));
    h.commit({other});
    REQUIRE(h.reaches(other));
    CHECK(h.http.hits(kChat) == 0);

    h.http.route(kChat, reply(QStringLiteral(R"({"matches": [[1, 1]]})")));
    const qint64 skipped = h.add(QStringLiteral("Weather again"));
    const qint64 apple = h.add(QStringLiteral("Apple harvest"));
    h.commit({skipped, apple});
    REQUIRE(h.reaches(apple));
    CHECK(h.appliedIds() == QVector<qint64>{apple});
    CHECK_FALSE(h.lastPrompt().contains("Weather again"));
}

TEST_CASE("AI rules stay silent while AI is off and skip what arrived meanwhile", "[ai_rules]") {
    Harness h;
    h.addRule(aiMatch(QStringLiteral("x")));
    h.set("ai.enabled", false);
    AiRules rules(h.storage.engine(), h.storage.settings(), h.ai, {});
    const qint64 missed = h.add(QStringLiteral("While off"));
    services::PostIngestEvent event;
    event.insertedIds = {missed};
    rules.articlesCommitted(event);
    CHECK_FALSE(test::waitFor([&] { return h.http.hits(kChat) > 0; }, 200));

    h.set("ai.enabled", true);
    REQUIRE(h.reaches(missed));
    CHECK(h.http.hits(kChat) == 0);
}

TEST_CASE("AI rules stop at the daily limit and resume the next day", "[ai_rules]") {
    Harness h;
    h.addRule(aiMatch(QStringLiteral("x")));
    h.set("ai.rules_daily_calls", 1);
    h.start();
    h.http.route(kChat, reply(QStringLiteral(R"({"matches": []})")));
    const qint64 first = h.add(QStringLiteral("One"));
    h.commit({first});
    REQUIRE(h.reaches(first));
    CHECK(h.applied.isEmpty());

    const qint64 second = h.add(QStringLiteral("Two"));
    h.commit({second});
    REQUIRE(test::waitFor([&] { return h.rules->status().limitReached; },
                          5'000 * test::kTimeScale));
    CHECK(h.http.hits(kChat) == 1);
    CHECK(h.cursor() == first);
    CHECK(h.rules->status().dailyLimit == 1);

    h.today = h.today.addDays(1);
    CHECK_FALSE(h.rules->status().limitReached);
    h.commit({second});
    REQUIRE(h.reaches(second));
    CHECK(h.http.hits(kChat) == 2);
}

TEST_CASE("AI rules retry after a server error and give up on a page the model cannot answer",
          "[ai_rules]") {
    Harness h;
    h.addRule(aiMatch(QStringLiteral("x")));
    h.start();

    h.http.route(kChat, test::ScriptedRoute().status(429));
    const qint64 first = h.add(QStringLiteral("One"));
    const qint64 before = h.cursor();
    h.commit({first});
    // A server that is busy is not the page's fault: it keeps being asked.
    REQUIRE(test::waitFor([&] { return h.http.hits(kChat) >= 5; }, 10'000 * test::kTimeScale));
    CHECK(h.cursor() == before);
    CHECK_FALSE(h.rules->status().lastError.isEmpty());
    h.http.route(kChat, reply(QStringLiteral(R"({"matches": [[1, 1]]})")));
    REQUIRE(h.reaches(first));
    CHECK(h.appliedIds() == QVector<qint64>{first});
    CHECK(h.rules->status().lastError.isEmpty());

    h.http.route(kChat, reply(QStringLiteral("I think the first one matches.")));
    const int hits = h.http.hits(kChat);
    const qint64 second = h.add(QStringLiteral("Two"));
    h.commit({second});
    REQUIRE(h.reaches(second));
    CHECK(h.http.hits(kChat) == hits + 3);
    CHECK(h.applied.size() == 1);
}

TEST_CASE("AI rules evaluate again when the actions could not be stored", "[ai_rules]") {
    Harness h;
    h.addRule(aiMatch(QStringLiteral("x")));
    h.start();
    h.applyWorks = false;
    h.http.route(kChat, reply(QStringLiteral(R"({"matches": [[1, 1]]})")));
    const qint64 id = h.add(QStringLiteral("One"));
    h.commit({id});
    REQUIRE(test::waitFor([&] { return h.http.hits(kChat) >= 2; }, 10'000 * test::kTimeScale));
    CHECK(h.cursor() < id);
    h.applyWorks = true;
    REQUIRE(h.reaches(id));
    CHECK(h.appliedIds() == QVector<qint64>{id});
}

TEST_CASE("AI rules see articles that reuse the ids of deleted ones", "[ai_rules]") {
    Harness h;
    h.addRule(aiMatch(QStringLiteral("x")));
    h.start();
    h.http.route(kChat, reply(QStringLiteral(R"({"matches": [[1, 1]]})")));
    const qint64 gone = h.add(QStringLiteral("From a feed about to be removed"));
    h.commit({gone});
    REQUIRE(h.reaches(gone));

    // Unfollowing the feed frees the highest ids, and the database hands them out again.
    test::execute(h.storage, QStringLiteral("DELETE FROM article WHERE id=%1").arg(gone));
    const qint64 reused = h.add(QStringLiteral("Fresh article"));
    REQUIRE(reused == gone);
    h.applied.clear();
    h.commit({reused});
    CHECK(test::waitFor([&] { return h.appliedIds() == QVector<qint64>{reused}; },
                        5'000 * test::kTimeScale));
}

}  // namespace tide
