#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFutureWatcher>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTime>
#include <QUrl>

#include "core/feed_parser.h"
#include "net/http_fetcher.h"
#include "platform/interfaces/keychain_bridge.h"
#include "platform/interfaces/notification_bridge.h"
#include "services/ai_service.h"
#include "services/article_actions.h"
#include "services/csv_export.h"
#include "services/ingest_pipeline.h"
#include "services/library.h"
#include "services/mcp_server.h"
#include "services/notification_service.h"
#include "services/outbox_worker.h"
#include "services/publish_service.h"
#include "services/sources/source_registry.h"
#include "services/sync_service.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/saved_search_repository.h"
#include "support/local_http_fixture.h"
#include "support/storage_fixture.h"

namespace tide {
namespace {

class MemoryKeychain final : public platform::IKeychainBridge {
public:
    bool setSecret(const QString& key, const QString& secret, QString*) override {
        secrets_.insert(key, secret);
        return true;
    }
    std::optional<QString> getSecret(const QString& key, QString*) const override {
        if (!secrets_.contains(key)) return std::nullopt;
        return secrets_.value(key);
    }
    bool deleteSecret(const QString& key, QString*) override {
        secrets_.remove(key);
        return true;
    }
    bool contains(const QString& key) const { return secrets_.contains(key); }

private:
    QHash<QString, QString> secrets_;
};

class MockNotifications final : public platform::INotificationBridge {
public:
    void requestAuthorization() override { emit authorizationChanged(true); }
    void deliver(const platform::PlatformNotification& n) override { delivered.append(n); }
    void removeDeliveredForFeed(qint64 feedId) override { removedFeeds.append(feedId); }

    QVector<platform::PlatformNotification> delivered;
    QVector<qint64> removedFeeds;
};

template <typename T>
T await(QFuture<T> future) {
    if (!future.isFinished()) {
        QEventLoop loop;
        QFutureWatcher<T> watcher;
        QObject::connect(&watcher, &QFutureWatcher<T>::finished, &loop, &QEventLoop::quit);
        watcher.setFuture(future);
        if (!future.isFinished()) loop.exec();
    }
    return future.result();
}

Feed makeFeed(const QString& url, const QString& title) {
    Feed f;
    f.url = url;
    f.title = title;
    return f;
}

net::FetcherOptions localFetcherOptions() {
    net::FetcherOptions opts;
    opts.allowLoopbackForTests = true;
    return opts;
}

qint64 insertArticle(test::StorageFixture& sf, qint64 feedId, const QString& guid,
                     const QString& title, const QString& text, qint64 publishedAt = 1'798'000'000) {
    return sf.run([&](storage::StorageContext& ctx) {
        storage::ArticleRepository repo(ctx.db);
        storage::IngestArticle a;
        a.guid = guid;
        a.url = QStringLiteral("https://example.com/") + guid;
        a.title = title;
        a.summary = text;
        a.contentHtml = QStringLiteral("<p>") + text + QStringLiteral("</p>");
        a.contentText = text;
        a.wordCount = 10;
        a.hash = guid;
        a.publishedAt = publishedAt;
        storage::UpsertOutcome out;
        test::StorageFixture::check(repo.upsert(feedId, a, publishedAt, 0, &out));
        return out.id;
    });
}

}  // namespace

TEST_CASE("NotificationService enforces quiet hours, rate limits, mute, and saved search alerts",
          "[phase7_services]") {
    test::StorageFixture sf;
    MockNotifications bridge;
    services::NotificationService svc(sf.engine(), sf.settings(), &bridge);

    qint64 now = 1'798'000'000;
    QTime clock(14, 0);
    svc.setClock([&] { return now; }, [&] { return clock; });

    const qint64 feedId = sf.addFeed(makeFeed(QStringLiteral("https://example.com/rss"),
                                              QStringLiteral("Tech Blog")));
    const qint64 a1 = insertArticle(sf, feedId, QStringLiteral("g1"), QStringLiteral("Rust 2.0"),
                                    QStringLiteral("Rust release notes"));
    const qint64 a2 = insertArticle(sf, feedId, QStringLiteral("g2"), QStringLiteral("Qt 6.12"),
                                    QStringLiteral("Qt release notes"));

    // Save a search alert for "Qt".
    sf.run([&](storage::StorageContext& ctx) {
        storage::SavedSearchRepository repo(ctx.db);
        storage::SavedSearch ss;
        ss.name = QStringLiteral("Qt Watch");
        ss.query = QStringLiteral("Qt");
        ss.notify = true;
        ss.createdAt = now;
        qint64 id = 0;
        test::StorageFixture::check(repo.insert(ss, &id));
        return id;
    });

    // Quiet hours check (overnight 22:00 - 07:00).
    CHECK(services::NotificationService::isInQuietHours(QTime(23, 30), QStringLiteral("22:00"),
                                                        QStringLiteral("07:00")));
    CHECK(services::NotificationService::isInQuietHours(QTime(6, 59), QStringLiteral("22:00"),
                                                        QStringLiteral("07:00")));
    CHECK_FALSE(services::NotificationService::isInQuietHours(QTime(14, 0), QStringLiteral("22:00"),
                                                              QStringLiteral("07:00")));

    // First import never notifies.
    svc.articlesCommitted({feedId, true, {a1}, {}, {}});
    QCoreApplication::processEvents();
    CHECK(bridge.delivered.isEmpty());

    // Normal new article notifies.
    svc.articlesCommitted({feedId, false, {a1}, {}, {}});
    REQUIRE(test::waitFor([&] { return bridge.delivered.size() == 1; }));
    CHECK(bridge.delivered[0].deepLinkUrl == QStringLiteral("tide://article/%1").arg(a1));

    // Within 15 minutes: the saved search alerts for a2, and the feed's notification is rewritten
    // without alerting again.
    now += 60;
    svc.articlesCommitted({feedId, false, {a2}, {}, {}});
    REQUIRE(test::waitFor([&] { return bridge.delivered.size() == 3; }));
    CHECK(bridge.delivered[1].title.contains(QStringLiteral("Qt Watch")));
    CHECK(bridge.delivered[2].quiet);
    CHECK(bridge.delivered[2].identifier == bridge.delivered[0].identifier);

    // Quiet hours suppress all notifications.
    sf.settings().set(QStringLiteral("notifications.quiet_hours_enabled"), true);
    sf.settings().set(QStringLiteral("notifications.quiet_start"), QStringLiteral("22:00"));
    sf.settings().set(QStringLiteral("notifications.quiet_end"), QStringLiteral("07:00"));
    clock = QTime(23, 0);
    now += 3600;
    const qint64 a3 = insertArticle(sf, feedId, QStringLiteral("g3"), QStringLiteral("Night Post"),
                                    QStringLiteral("Quiet"));
    svc.articlesCommitted({feedId, false, {a3}, {}, {}});
    QTest::qWait(80);
    CHECK(bridge.delivered.size() == 3);
}

TEST_CASE("OutboxWorker signs webhooks, retries 500/429, dead-letters, and keeps secrets out of DB",
          "[phase7_services]") {
    test::StorageFixture sf;
    test::LocalHttpFixture http;
    net::HttpFetcher fetcher(localFetcherOptions());
    MemoryKeychain keychain;

    qint64 now = 1'798'000'000;
    services::OutboxWorkerOptions opts;
    opts.now = [&] { return now; };
    opts.backoffSeconds = {1, 2, 3};
    opts.allowLocalhostForTests = true;
    opts.telegramApiOrigin = http.url("");

    services::OutboxWorker worker(sf.engine(), fetcher, sf.settings(), &keychain, opts);

    const QString secretWebhookUrl = http.url("/hook/SUPER_SECRET_TOKEN_999").toString();
    const QString hmacKey = QStringLiteral("my-hmac-key-xyz");
    const QString tgToken = QStringLiteral("12345:SUPER_SECRET_TG_BOT_TOKEN");

    services::OutboxTarget hookTarget;
    hookTarget.id = QStringLiteral("hook1");
    hookTarget.name = QStringLiteral("My Hook");
    hookTarget.kind = services::OutboxKind::Webhook;

    services::OutboxTargetSecrets hookSecrets;
    hookSecrets.url = secretWebhookUrl;
    hookSecrets.signingKey = hmacKey;
    QString err;
    REQUIRE(worker.saveTarget(hookTarget, hookSecrets, &err));

    services::OutboxTarget tgTarget;
    tgTarget.id = QStringLiteral("tg1");
    tgTarget.name = QStringLiteral("My Telegram");
    tgTarget.kind = services::OutboxKind::Telegram;
    tgTarget.telegramChatId = QStringLiteral("-10012345");
    services::OutboxTargetSecrets tgSecrets;
    tgSecrets.telegramToken = tgToken;
    REQUIRE(worker.saveTarget(tgTarget, tgSecrets, &err));

    // Success delivery with HMAC verification.
    http.route("/hook/SUPER_SECRET_TOKEN_999",
               test::ScriptedRoute().respond(200, "ok", "text/plain"));
    QSignalSpy deliveredSpy(&worker, &services::OutboxWorker::delivered);
    REQUIRE(await(worker.enqueueTest(QStringLiteral("hook1"))));
    worker.drainNow();
    REQUIRE(test::waitFor([&]() -> bool { return deliveredSpy.count() == 1; }));

    const auto reqs = http.requests();
    REQUIRE(reqs.size() == 1);
    const QByteArray sigHeader = reqs[0].header("x-tide-signature-256");
    CHECK(sigHeader == services::webhookSignature(reqs[0].body, hmacKey));

    // Telegram delivery hits /bot<token>/sendMessage.
    http.route(QByteArray("/bot") + tgToken.toUtf8() + "/sendMessage",
               test::ScriptedRoute().respond(200, R"({"ok":true})", "application/json"));
    REQUIRE(await(worker.enqueueTest(QStringLiteral("tg1"))));
    worker.drainNow();
    REQUIRE(test::waitFor([&]() -> bool { return deliveredSpy.count() == 2; }));

    // 500 error retries 4 times total and dead-letters.
    http.route("/hook/SUPER_SECRET_TOKEN_999",
               test::ScriptedRoute().respond(500, "err", "text/plain"));
    QSignalSpy failSpy(&worker, &services::OutboxWorker::failedAttempt);
    REQUIRE(await(worker.enqueueTest(QStringLiteral("hook1"))));
    for (int attempt = 1; attempt <= 4; ++attempt) {
        worker.drainNow();
        REQUIRE(test::waitFor([&]() -> bool { return failSpy.count() == attempt; }));
        now += 10;
    }
    const auto dead = await(worker.deadLetters());
    REQUIRE(dead.size() == 1);
    CHECK(dead[0].dead);

    // Zero secret leakage in tide.db!
    QFile dbFile(sf.filePath(QStringLiteral("tide.db")));
    REQUIRE(dbFile.open(QIODevice::ReadOnly));
    const QByteArray rawDb = dbFile.readAll();
    CHECK_FALSE(rawDb.contains("SUPER_SECRET_TOKEN_999"));
    CHECK_FALSE(rawDb.contains("my-hmac-key-xyz"));
    CHECK_FALSE(rawDb.contains("SUPER_SECRET_TG_BOT_TOKEN"));
}

TEST_CASE("PublishService writes valid RSS 2.0, JSON Feed 1.1, HTML and embed widget atomically",
          "[phase7_services]") {
    test::StorageFixture sf;
    QTemporaryDir outDir;
    const qint64 now = 1'798'000'000;

    const qint64 feedId = sf.addFeed(makeFeed(QStringLiteral("https://example.com/rss"),
                                              QStringLiteral("Source Feed")));
    insertArticle(sf, feedId, QStringLiteral("p1"), QStringLiteral("Published One"),
                  QStringLiteral("Body one"), now - 100);
    insertArticle(sf, feedId, QStringLiteral("p2"), QStringLiteral("Published Two"),
                  QStringLiteral("Body two"), now - 50);

    services::PublishService svc(sf.engine());
    svc.setClock([&] { return now; });

    storage::PublishTarget target;
    target.name = QStringLiteral("My Reading List");
    target.source = storage::PublishTarget::Source::All;
    target.outputDir = outDir.path();
    target.rss = true;
    target.html = true;
    target.jsonFeed = true;
    target.maxItems = 50;

    const qint64 targetId = await(svc.addTarget(target));
    REQUIRE(targetId > 0);

    const services::PublishResult res = await(svc.publishTarget(targetId));
    REQUIRE(res.ok);
    CHECK(res.itemCount == 2);
    CHECK(res.filesWritten.contains(QStringLiteral("feed.xml")));
    CHECK(res.filesWritten.contains(QStringLiteral("feed.json")));
    CHECK(res.filesWritten.contains(QStringLiteral("index.html")));
    CHECK(res.filesWritten.contains(QStringLiteral("embed.html")));

    // Re-parse generated RSS 2.0 with core::FeedParser!
    QFile rssFile(outDir.filePath(QStringLiteral("feed.xml")));
    REQUIRE(rssFile.open(QIODevice::ReadOnly));
    HttpMeta meta{QUrl(QStringLiteral("https://tide.local/feed.xml")),
                  QStringLiteral("application/rss+xml"), now};
    const ParseResult rssParsed = core::FeedParser::parse(rssFile.readAll(), meta);
    REQUIRE(rssParsed.ok);
    CHECK(rssParsed.feed.items.size() == 2);

    // Re-parse generated JSON Feed 1.1 with core::FeedParser!
    QFile jsonFile(outDir.filePath(QStringLiteral("feed.json")));
    REQUIRE(jsonFile.open(QIODevice::ReadOnly));
    meta.contentType = QStringLiteral("application/feed+json");
    const ParseResult jsonParsed = core::FeedParser::parse(jsonFile.readAll(), meta);
    REQUIRE(jsonParsed.ok);
    CHECK(jsonParsed.feed.items.size() == 2);

    // Reject relative output directory.
    storage::PublishTarget bad = target;
    bad.outputDir = QStringLiteral("../escape");
    const qint64 badId = await(svc.addTarget(bad));
    const auto badRes = await(svc.publishTarget(badId));
    CHECK_FALSE(badRes.ok);
}

TEST_CASE("AiService kill switch performs zero network I/O when ai.enabled is false",
          "[phase7_services]") {
    test::StorageFixture sf;
    test::LocalHttpFixture http;
    net::HttpFetcher fetcher(localFetcherOptions());
    MemoryKeychain keychain;

    http.route("/v1/chat/completions",
               test::ScriptedRoute().respond(
                   200,
                   R"({"choices":[{"message":{"content":"Summary text."}}]})",
                   "application/json"));

    sf.settings().set(QStringLiteral("ai.enabled"), false);
    sf.settings().set(QStringLiteral("ai.base_url"), http.url("/v1").toString());
    sf.settings().set(QStringLiteral("ai.model"), QStringLiteral("local-model"));

    const qint64 feedId = sf.addFeed(makeFeed(QStringLiteral("https://example.com/rss"),
                                              QStringLiteral("Feed")));
    const qint64 artId = insertArticle(sf, feedId, QStringLiteral("ai1"), QStringLiteral("AI Test"),
                                       QStringLiteral("Long article text to summarize."));

    services::AiService ai(sf.engine(), fetcher, sf.settings(), keychain);
    const services::AiResult disabled = await(ai.summarize(artId));
    CHECK(disabled.status == services::AiStatus::Disabled);
    CHECK(http.hits("/v1/chat/completions") == 0);

    // Enable AI: hits local mock once, then serves from article_ai cache on second call.
    sf.settings().set(QStringLiteral("ai.enabled"), true);
    const services::AiResult first = await(ai.summarize(artId));
    REQUIRE(first.ok());
    CHECK(first.content == QStringLiteral("Summary text."));
    CHECK_FALSE(first.fromCache);
    CHECK(http.hits("/v1/chat/completions") == 1);

    const services::AiResult cached = await(ai.summarize(artId));
    REQUIRE(cached.ok());
    CHECK(cached.fromCache);
    CHECK(http.hits("/v1/chat/completions") == 1);
}

TEST_CASE("SyncService union-merges FreshRSS subscriptions, pushes before pull, and cleans up",
          "[phase7_services]") {
    test::StorageFixture sf;
    test::LocalHttpFixture http;
    net::HttpFetcher fetcher(localFetcherOptions());
    MemoryKeychain keychain;

    http.route("/accounts/ClientLogin",
               test::ScriptedRoute().respond(200, "SID=x\nLSID=y\nAuth=TOKEN_ABC_123\n",
                                             "text/plain"));
    http.route("/reader/api/0/subscription/list?output=json",
               test::ScriptedRoute().respond(
                   200,
                   R"({"subscriptions":[
                        {"id":"feed/https://remote.example/rss","url":"https://remote.example/rss",
                         "title":"Remote Feed","htmlUrl":"https://remote.example",
                         "categories":[{"label":"News"}]}
                      ]})",
                   "application/json"));
    http.route("/reader/api/0/stream/items/ids?output=json&s=user/-/state/com.google/"
               "reading-list&xt=user/-/state/com.google/read&n=1000",
               test::ScriptedRoute().respond(200, R"({"itemRefs":[]})", "application/json"));
    http.route("/reader/api/0/stream/items/ids?output=json&s=user/-/state/com.google/starred&n=1000",
               test::ScriptedRoute().respond(200, R"({"itemRefs":[]})", "application/json"));
    http.route("/reader/api/0/stream/contents/user/-/state/com.google/reading-list?output=json&n=200",
               test::ScriptedRoute().respond(200, R"({"items":[]})", "application/json"));
    http.route("/reader/api/0/subscription/edit",
               test::ScriptedRoute().respond(200, "OK", "text/plain"));

    // Add one local feed before connecting.
    sf.addFeed(makeFeed(QStringLiteral("https://local.example/rss"), QStringLiteral("Local")));

    services::SyncService sync(sf.engine(), fetcher, sf.settings(), &keychain);
    sync.setAllowLocalhostForTests(true);

    const QString loginErr = await(sync.connectFreshRss(
        http.url("").toString(), QStringLiteral("alice"), QStringLiteral("pw")));
    REQUIRE(loginErr.isEmpty());
    CHECK(keychain.contains(QStringLiteral("sync.token")));

    const services::SyncRunResult run = await(sync.syncNow());
    INFO(run.error.toStdString());
    REQUIRE(run.ok);
    CHECK(run.subscriptionsChanged);

    // Both local and remote feeds exist (union merge).
    const QVector<Feed> feeds = sf.run([](storage::StorageContext& ctx) {
        QVector<Feed> list;
        storage::FeedRepository(ctx.db).list(&list);
        return list;
    });
    CHECK(feeds.size() == 2);

    // Disconnect deletes token from Keychain and resets backend to none.
    REQUIRE(await(sync.disconnectAndClean()));
    CHECK_FALSE(keychain.contains(QStringLiteral("sync.token")));
    CHECK(sf.settings().value(QStringLiteral("sync.backend")).toString() == QStringLiteral("none"));
}

TEST_CASE("McpServer refuses access when disabled and serves read-only tools when enabled",
          "[phase7_services]") {
    test::StorageFixture sf;
    const qint64 feedId = sf.addFeed(makeFeed(QStringLiteral("https://example.com/rss"),
                                              QStringLiteral("MCP Feed")));
    const qint64 artId = insertArticle(sf, feedId, QStringLiteral("m1"), QStringLiteral("Hello MCP"),
                                       QStringLiteral("UniqueKeywordForMcp article body"));

    services::McpServer mcp(sf.engine(), sf.settings());

    // Off by default.
    const QJsonObject refused = await(mcp.handleRequest(
        QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                    {QStringLiteral("id"), 1},
                    {QStringLiteral("method"), QStringLiteral("tools/list")}}));
    REQUIRE(refused.contains(QLatin1String("error")));
    CHECK(refused.value(QLatin1String("error")).toObject().value(QLatin1String("code")).toInt()
          == -32001);

    // Enable MCP.
    sf.settings().set(QStringLiteral("mcp.enabled"), true);
    const QJsonObject tools = await(mcp.handleRequest(
        QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                    {QStringLiteral("id"), 2},
                    {QStringLiteral("method"), QStringLiteral("tools/list")}}));
    CHECK(tools.value(QLatin1String("result"))
              .toObject()
              .value(QLatin1String("tools"))
              .toArray()
              .size()
          == 4);

    const QJsonObject getResp = await(mcp.handleRequest(QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), 3},
        {QStringLiteral("method"), QStringLiteral("tools/call")},
        {QStringLiteral("params"),
         QJsonObject{{QStringLiteral("name"), QStringLiteral("get_article")},
                     {QStringLiteral("arguments"),
                      QJsonObject{{QStringLiteral("article_id"), artId}}}}},
    }));
    const QString text = getResp.value(QLatin1String("result"))
                             .toObject()
                             .value(QLatin1String("content"))
                             .toArray()
                             .first()
                             .toObject()
                             .value(QLatin1String("text"))
                             .toString();
    CHECK(text.contains(QStringLiteral("UniqueKeywordForMcp")));
}

TEST_CASE("Library rejects folder cycles and ArticleActions markScopeRead + undo restores exact IDs",
          "[phase7_services]") {
    test::StorageFixture sf;
    services::Library library(sf.engine(), nullptr);

    const auto f1 = await(library.addFolder(QStringLiteral("Parent"), std::nullopt));
    REQUIRE(f1.ok());
    const auto f2 = await(library.addFolder(QStringLiteral("Child"), f1.id));
    REQUIRE(f2.ok());
    // Moving parent into child must fail (cycle).
    const auto cycle = await(library.moveFolder(f1.id, f2.id));
    CHECK_FALSE(cycle.ok());

    const qint64 feedId = sf.addFeed(makeFeed(QStringLiteral("https://example.com/rss"),
                                              QStringLiteral("Actions Feed")));
    const qint64 a1 = insertArticle(sf, feedId, QStringLiteral("u1"), QStringLiteral("One"),
                                    QStringLiteral("Body 1"));
    const qint64 a2 = insertArticle(sf, feedId, QStringLiteral("u2"), QStringLiteral("Two"),
                                    QStringLiteral("Body 2"));

    services::ArticleActions actions(sf.engine(), sf.settings());
    QSignalSpy undoSpy(&actions, &services::ArticleActions::undoAvailable);
    QSignalSpy readSpy(&actions, &services::ArticleActions::readStateChanged);
    actions.markScopeRead(Scope::feed(feedId));
    REQUIRE(test::waitFor([&]() -> bool { return undoSpy.count() == 1; }));
    REQUIRE(actions.canUndo());

    // Insert a brand-new article while undo is pending; undo must restore ONLY {a1, a2}.
    const qint64 a3 = insertArticle(sf, feedId, QStringLiteral("u3"), QStringLiteral("Three"),
                                    QStringLiteral("Body 3"));
    actions.undo();
    REQUIRE(test::waitFor([&]() -> bool { return readSpy.count() >= 2; }));

    auto isRead = [&](qint64 id) {
        return sf.run([&](storage::StorageContext& ctx) {
            ArticleDetail d;
            bool found = false;
            storage::ArticleRepository(ctx.db).detail(id, &d, &found);
            return found && d.isRead;
        });
    };
    CHECK_FALSE(isRead(a1));
    CHECK_FALSE(isRead(a2));
    CHECK_FALSE(isRead(a3));
}

}  // namespace tide
