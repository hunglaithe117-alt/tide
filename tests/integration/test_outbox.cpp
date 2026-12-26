// OutboxWorker: rate limits, signatures, target validation, dispatch order, and what may be shown
// of a target.
#include <catch2/catch_test_macros.hpp>

#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>

#include "net/http_fetcher.h"
#include "platform/interfaces/keychain_bridge.h"
#include "services/outbox_worker.h"
#include "storage/repositories/outbox_repository.h"
#include "support/local_http_fixture.h"
#include "support/sanitizer.h"
#include "support/storage_fixture.h"
#include "integration/area_helpers.h"

namespace tide {
namespace {

class MemoryKeychain final : public platform::IKeychainBridge {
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

struct Outbox {
    test::StorageFixture sf;
    test::LocalHttpFixture http;
    net::HttpFetcher fetcher{test::fixtureOptions()};
    MemoryKeychain keychain;
    qint64 now = 1'798'000'000;
    services::OutboxWorker worker{sf.engine(), fetcher, sf.settings(), &keychain, options()};

    services::OutboxWorkerOptions options() {
        services::OutboxWorkerOptions opts;
        opts.now = [this] { return now; };
        opts.allowLocalhostForTests = true;
        return opts;
    }

    services::OutboxTarget webhook(const QString& signingKey = {}) {
        services::OutboxTarget target;
        target.id = QStringLiteral("hook");
        target.name = QStringLiteral("Hook");
        target.kind = services::OutboxKind::Webhook;
        services::OutboxTargetSecrets secrets;
        secrets.url = http.url("/hook").toString();
        secrets.signingKey = signingKey;
        QString error;
        REQUIRE(worker.saveTarget(target, secrets, &error));
        return target;
    }

    QVector<storage::OutboxRow> pending() {
        return sf.run([](storage::StorageContext& ctx) {
            QVector<storage::OutboxRow> rows;
            storage::OutboxRepository(ctx.db).due(std::numeric_limits<qint64>::max(), 100, &rows);
            return rows;
        });
    }
};

bool waitForCount(const QSignalSpy& spy, qsizetype count) {
    return test::waitFor([&] { return spy.count() >= count; }, 30'000 * test::kTimeScale);
}

}  // namespace

TEST_CASE("a 429 Retry-After is honoured between a minute and a day", "[outbox]") {
    Outbox f;
    f.webhook();
    QSignalSpy failed(&f.worker, &services::OutboxWorker::failedAttempt);
    REQUIRE(test::finished(f.worker.enqueueTest(QStringLiteral("hook"))));

    const QVector<QPair<QByteArray, qint64>> cases{
        {"600", 600}, {"5", 60}, {"999999", 24 * 60 * 60}};
    qsizetype attempt = 0;
    for (const auto& [header, expected] : cases) {
        f.http.route("/hook", test::ScriptedRoute()
                                  .respond(429, "slow down", "text/plain")
                                  .header("Retry-After", header));
        f.worker.drainNow();
        REQUIRE(waitForCount(failed, ++attempt));
        const auto rows = f.pending();
        REQUIRE(rows.size() == 1);
        CHECK(rows[0].nextAttemptAt - f.now == expected);
        CHECK(rows[0].attempts == attempt);
        f.now = rows[0].nextAttemptAt;
    }
}

TEST_CASE("the webhook signature verifies the body sent and not a tampered one", "[outbox]") {
    Outbox f;
    const QString key = QStringLiteral("signing-secret");
    f.webhook(key);
    f.http.route("/hook", test::ScriptedRoute().respond(200, "ok", "text/plain"));
    QSignalSpy delivered(&f.worker, &services::OutboxWorker::delivered);
    REQUIRE(test::finished(f.worker.enqueueTest(QStringLiteral("hook"))));
    f.worker.drainNow();
    REQUIRE(waitForCount(delivered, 1));

    const auto requests = f.http.requests();
    REQUIRE(requests.size() == 1);
    const QByteArray signature = requests[0].header("x-tide-signature-256");
    QByteArray body = requests[0].body;
    CHECK(services::webhookSignature(body, key) == signature);
    CHECK(services::webhookSignature(body, QStringLiteral("other-key")) != signature);
    body[body.size() / 2] = static_cast<char>(body.at(body.size() / 2) ^ 1);
    CHECK(services::webhookSignature(body, key) != signature);
}

TEST_CASE("a plain http webhook is refused when it is saved", "[outbox]") {
    test::StorageFixture sf;
    net::HttpFetcher fetcher;
    MemoryKeychain keychain;
    services::OutboxWorker worker(sf.engine(), fetcher, sf.settings(), &keychain);

    services::OutboxTarget target;
    target.id = QStringLiteral("hook");
    target.name = QStringLiteral("Hook");
    target.kind = services::OutboxKind::Webhook;
    const auto save = [&](const QString& url, QString* error) {
        services::OutboxTargetSecrets secrets;
        secrets.url = url;
        return worker.saveTarget(target, secrets, error);
    };

    QString error;
    CHECK_FALSE(save(QStringLiteral("http://hooks.example.invalid/T/secret"), &error));
    CHECK(error.contains(QStringLiteral("https://")));
    CHECK_FALSE(save(QStringLiteral("ftp://hooks.example.invalid/x"), &error));
    CHECK(worker.targets().isEmpty());
    CHECK(keychain.secrets.isEmpty());

    // This computer is the one exception, and only when both switches allow it.
    CHECK_FALSE(save(QStringLiteral("http://127.0.0.1:9/hook"), &error));
    target.allowLocalhost = true;
    CHECK_FALSE(save(QStringLiteral("http://127.0.0.1:9/hook"), &error));
    sf.settings().set(QStringLiteral("network.allow_local_feeds"), true);
    CHECK(save(QStringLiteral("http://127.0.0.1:9/hook"), &error));
}

TEST_CASE("due messages are sent longest due first and removed once delivered", "[outbox]") {
    Outbox f;
    f.webhook();
    f.http.route("/hook", test::ScriptedRoute().respond(200, "ok", "text/plain"));

    // Inserted out of order; the number is the order they are due in. Each request waits out the
    // gap between two calls to one host, so the list is short.
    const QVector<int> inserted{3, 1, 5, 2, 4};
    f.sf.run([&](storage::StorageContext& ctx) {
        storage::OutboxRepository repo(ctx.db);
        for (const int n : inserted) {
            storage::OutboxRow row;
            row.kind = QStringLiteral("webhook");
            row.targetKey = QStringLiteral("hook");
            row.payloadJson = QStringLiteral("{\"article\":{\"title\":\"%1\"}}").arg(n);
            row.createdAt = f.now - 100;
            row.nextAttemptAt = f.now - 100 + n;
            qint64 id = 0;
            test::StorageFixture::check(repo.insert(row, &id));
        }
        return true;
    });

    QSignalSpy delivered(&f.worker, &services::OutboxWorker::delivered);
    f.worker.drainNow();
    REQUIRE(waitForCount(delivered, inserted.size()));

    QStringList order;
    for (const auto& request : f.http.requests()) {
        order.append(QJsonDocument::fromJson(request.body)
                         .object()
                         .value(QLatin1String("article"))
                         .toObject()
                         .value(QLatin1String("title"))
                         .toString());
    }
    INFO("received " << order.join(QLatin1Char(',')).toStdString());
    CHECK(order == QStringList{"1", "2", "3", "4", "5"});
    CHECK(test::scalar(f.sf, QStringLiteral("SELECT count(*) FROM outbox")) == "0");
}

TEST_CASE("a message queued while articles are stored is sent without a nudge", "[outbox]") {
    Outbox f;
    f.webhook();
    f.http.route("/hook", test::ScriptedRoute().respond(200, "ok", "text/plain"));
    const qint64 feed = f.sf.addFeed(test::feedNamed(QStringLiteral("queue")));
    const qint64 article = test::addArticle(
        f.sf, feed, test::article(QStringLiteral("q1"), QStringLiteral("Queued")));

    QSignalSpy delivered(&f.worker, &services::OutboxWorker::delivered);
    f.worker.start();
    const auto enqueue = f.worker.ingestEnqueuer();
    f.sf.run([&](storage::StorageContext& ctx) {
        test::StorageFixture::check(enqueue(ctx.db, QStringLiteral("hook"), article, f.now));
        return true;
    });
    CHECK(waitForCount(delivered, 1));
}

TEST_CASE("only the host of a target is shown, and a signing key can be removed", "[outbox]") {
    test::StorageFixture sf;
    net::HttpFetcher fetcher;
    MemoryKeychain keychain;
    services::OutboxWorker worker(sf.engine(), fetcher, sf.settings(), &keychain);

    services::OutboxTarget target;
    target.id = worker.newTargetId(QStringLiteral("Team News"));
    CHECK(target.id == "team-news");
    target.name = QStringLiteral("Team News");
    target.kind = services::OutboxKind::Webhook;
    services::OutboxTargetSecrets secrets;
    secrets.url = QStringLiteral("https://user:pw@hooks.example.invalid/services/SECRET?k=SECRET");
    secrets.signingKey = QStringLiteral("key");
    QString error;
    REQUIRE(worker.saveTarget(target, secrets, &error));

    CHECK(worker.redactedHost(target.id) == "hooks.example.invalid");
    // A second target of the same name must not take over the first one's secrets.
    CHECK(worker.newTargetId(QStringLiteral("Team News")) == "team-news-2");
    CHECK(worker.hasSigningKey(target.id));

    services::OutboxTargetSecrets keep;
    REQUIRE(worker.saveTarget(target, keep, &error));
    CHECK(worker.hasSigningKey(target.id));
    keep.removeSigningKey = true;
    REQUIRE(worker.saveTarget(target, keep, &error));
    CHECK_FALSE(worker.hasSigningKey(target.id));
    CHECK(keychain.secrets.value(services::OutboxWorker::urlSecretKey(target.id)) == secrets.url);
}

}  // namespace tide
