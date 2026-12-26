// AiService against a local chat endpoint: the kill switch, what is stored, which addresses are
// accepted and what an error turns into (T7.7 a, c to f).
#include <catch2/catch_test_macros.hpp>

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "integration/area_helpers.h"
#include "net/http_fetcher.h"
#include "services/ai_service.h"
#include "services/local_endpoint.h"

namespace tide {
namespace {

using services::AiStatus;
using test::column;
using test::finished;
using test::scalar;

const QByteArray kChat = "/v1/chat/completions";

class Keychain final : public platform::IKeychainBridge {
public:
    bool setSecret(const QString& key, const QString& secret, QString*) override {
        secrets.insert(key, secret);
        return true;
    }
    std::optional<QString> getSecret(const QString& key, QString*) const override {
        if (!secrets.contains(key)) return std::nullopt;
        return secrets.value(key);
    }
    bool deleteSecret(const QString& key, QString*) override {
        secrets.remove(key);
        return true;
    }

    QHash<QString, QString> secrets;
};

test::ScriptedRoute reply(const QString& content) {
    const QJsonObject body{
        {QStringLiteral("choices"),
         QJsonArray{QJsonObject{
             {QStringLiteral("message"),
              QJsonObject{{QStringLiteral("content"), content}}}}}}};
    return test::ScriptedRoute().respond(200, QJsonDocument(body).toJson(), "application/json");
}

struct Harness {
    test::StorageFixture storage;
    test::LocalHttpFixture http;
    // Configured as in the app: loopback is reachable only because the service asks for it.
    net::HttpFetcher fetcher{services::AiService::fetcherOptions()};
    Keychain keychain;
    services::AiService ai{storage.engine(), fetcher, storage.settings(), keychain};
    qint64 articleId = test::addArticle(
        storage, storage.addFeed(test::feedNamed(QStringLiteral("a"))),
        test::article(QStringLiteral("g"), QStringLiteral("Title"),
                      QStringLiteral("Some article text to work on.")));

    Harness() {
        set("ai.base_url", http.url("/v1").toString());
        set("ai.model", QStringLiteral("local-model"));
        set("ai.enabled", true);
    }
    void set(const char* key, const QVariant& value) {
        REQUIRE(storage.settings().set(QString::fromLatin1(key), value));
    }
};

}  // namespace

TEST_CASE("with AI off no public method sends anything", "[ai_service]") {
    Harness h;
    h.http.route(kChat, reply(QStringLiteral("must not be asked for")));
    h.ai.setSelectorRunner([](const QString&, const QUrl&, const services::SelectorSuggestion&) {
        return services::SelectorProbe{5, {}};
    });
    h.set("ai.enabled", false);

    CHECK(finished(h.ai.summarize(h.articleId)).status == AiStatus::Disabled);
    CHECK(finished(h.ai.summarize(h.articleId, true)).status == AiStatus::Disabled);
    CHECK(finished(h.ai.translate(h.articleId, QStringLiteral("vi"))).status
          == AiStatus::Disabled);
    CHECK(finished(h.ai.testConnection()).status == AiStatus::Disabled);
    CHECK(finished(h.ai.complete({QStringLiteral("s"), QStringLiteral("u")},
                                 net::FetchLane::Interactive))
              .status
          == AiStatus::Disabled);
    CHECK(finished(h.ai.suggestSelectors(QStringLiteral("<html><body>x</body></html>"),
                                         QUrl(QStringLiteral("https://example.com/"))))
              .status
          == AiStatus::Disabled);
    CHECK(h.http.requests().isEmpty());
}

TEST_CASE("a translation is stored beside the summary", "[ai_service]") {
    Harness h;
    h.http.route(kChat, reply(QStringLiteral("A summary.")));
    REQUIRE(finished(h.ai.summarize(h.articleId)).ok());
    h.http.route(kChat, reply(QStringLiteral("M\u1ed9t b\u1ea3n d\u1ecbch.")));
    REQUIRE(finished(h.ai.translate(h.articleId, QStringLiteral("vi"))).ok());

    CHECK(column(h.storage, QStringLiteral("SELECT kind || '/' || target_lang || '/' || content "
                                           "FROM article_ai ORDER BY kind"))
          == QStringList{QStringLiteral("summary//A summary."),
                         QStringLiteral("translation/vi/M\u1ed9t b\u1ea3n d\u1ecbch.")});
    const int hits = h.http.hits(kChat);
    CHECK(finished(h.ai.translate(h.articleId, QStringLiteral("vi"))).fromCache);
    CHECK(h.http.hits(kChat) == hits);
}

TEST_CASE("a refused key is reported once and not retried", "[ai_service]") {
    Harness h;
    h.http.route(kChat, test::ScriptedRoute().respond(
                            401, R"({"error":{"message":"bad key"}})", "application/json"));
    const auto result = finished(h.ai.summarize(h.articleId));
    CHECK(result.status == AiStatus::Unauthorized);
    CHECK_FALSE(test::waitFor([&] { return h.http.hits(kChat) > 1; }, 1'500));
    CHECK(h.http.hits(kChat) == 1);
    CHECK(scalar(h.storage, QStringLiteral("SELECT COUNT(*) FROM article_ai"))
          == QStringLiteral("0"));
}

TEST_CASE("a server error carries the provider's message, cut short", "[ai_service]") {
    Harness h;
    const QByteArray message = "model exploded " + QByteArray(1000, 'x') + " END";
    h.http.route(kChat, test::ScriptedRoute().respond(
                            500, R"({"error":{"message":")" + message + R"("}})",
                            "application/json"));
    const auto result = finished(h.ai.summarize(h.articleId));
    CHECK(result.status == AiStatus::BadResponse);
    CHECK(result.message.contains(QStringLiteral("model exploded")));
    CHECK_FALSE(result.message.contains(QStringLiteral("END")));
    CHECK(result.message.size() < 300);
}

TEST_CASE("a changed model is used for the next request", "[ai_service]") {
    Harness h;
    h.http.route(kChat, reply(QStringLiteral("ready")));
    REQUIRE(finished(h.ai.testConnection()).ok());
    h.set("ai.model", QStringLiteral("another-model"));
    REQUIRE(finished(h.ai.testConnection()).ok());
    const auto requests = h.http.requests();
    REQUIRE(requests.size() == 2);
    CHECK(requests.at(0).body.contains("local-model"));
    CHECK(requests.at(1).body.contains("another-model"));
}

TEST_CASE("plain http is accepted on this machine and refused elsewhere", "[ai_service]") {
    const auto local = services::checkEndpoint(QStringLiteral("http://127.0.0.1:11434"));
    CHECK(local.error.isEmpty());
    CHECK(local.url.isValid());
    const auto remote = services::checkEndpoint(QStringLiteral("http://example.com"));
    CHECK_FALSE(remote.error.isEmpty());
    CHECK_FALSE(remote.url.isValid());
    CHECK(services::checkEndpoint(QStringLiteral("https://example.com")).error.isEmpty());

    // The service refuses before anything is sent. ".invalid" never resolves.
    Harness h;
    h.set("ai.base_url", QStringLiteral("http://ai.invalid/v1"));
    const auto refused = finished(h.ai.testConnection());
    CHECK(refused.status == AiStatus::NotConfigured);
    CHECK(refused.message == services::checkEndpoint(QStringLiteral("http://ai.invalid")).error);

    // And a loopback address really is reached.
    h.set("ai.base_url", h.http.url("/v1").toString());
    h.http.route(kChat, reply(QStringLiteral("ready")));
    CHECK(finished(h.ai.testConnection()).ok());
    CHECK(h.http.hits(kChat) == 1);
}

}  // namespace tide
