// Behaviour the plan asked for that was missing: webhooks sent right after their commit,
// notification permission and held articles, source adapter limits, and a few untested basics.
#include <catch2/catch_test_macros.hpp>

#include <QElapsedTimer>
#include <QSignalSpy>
#include <QTest>
#include <QTime>

#include <memory>

#include "core/feed_parser.h"
#include "core/rule_engine.h"
#include "integration/area_helpers.h"
#include "net/http_fetcher.h"
#include "platform/interfaces/notification_bridge.h"
#include "services/ingest_pipeline.h"
#include "services/notification_service.h"
#include "services/outbox_worker.h"
#include "services/sources/source_adapters.h"
#include "services/sources/source_parser.h"
#include "storage/repositories/rule_repository.h"

namespace tide {
namespace {

using services::IngestJob;
using services::IngestOutcome;
using test::finished;
using test::scalar;

constexpr qint64 kNow = 1'798'000'000;

class Keychain final : public platform::IKeychainBridge {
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

private:
    QHash<QString, QString> secrets_;
};

class Notifications final : public platform::INotificationBridge {
public:
    void requestAuthorization() override { ++authorizationRequests; }
    void deliver(const platform::PlatformNotification& n) override { delivered.append(n); }
    void removeDeliveredForFeed(qint64) override {}

    int authorizationRequests = 0;
    QVector<platform::PlatformNotification> delivered;
};

QByteArray rss(const QByteArray& items) {
    return "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>News</title>"
           "<link>https://example.com/</link><description>All of it</description>" +
           items + "</channel></rss>";
}

QByteArray item(const QByteArray& guid, const QByteArray& title) {
    return "<item><guid>" + guid + "</guid><title>" + title + "</title><link>https://example.com/" +
           guid + "</link><author>ann@example.com (Ann)</author>"
           "<pubDate>Mon, 01 Jun 2026 10:00:00 GMT</pubDate>"
           "<enclosure url=\"https://example.com/" + guid + ".mp3\" type=\"audio/mpeg\" "
           "length=\"12\"/><description><![CDATA[<p>Body of " + guid + "</p>]]></description></item>";
}

net::FetchResult response(const QByteArray& body, const QString& url) {
    net::FetchResult result;
    result.status = net::FetchStatus::Ok;
    result.httpStatus = 200;
    result.contentType = QStringLiteral("application/rss+xml");
    result.finalUrl = QUrl(url);
    result.body = std::make_shared<const QByteArray>(body);
    result.bytesRead = body.size();
    return result;
}

IngestJob jobFor(const Feed& feed, const QByteArray& body) {
    IngestJob job;
    job.feed = feed;
    job.response = response(body, feed.url);
    job.startedAt = kNow - 1;
    job.finishedAt = kNow;
    return job;
}

// A feed that has been fetched before, so that its new articles are news.
qint64 subscribedFeed(test::StorageFixture& fixture) {
    const qint64 id = fixture.addFeed(test::feedNamed(QStringLiteral("a")));
    test::execute(fixture, QStringLiteral("UPDATE feed SET last_success_at=%1").arg(kNow - 100));
    return id;
}

void addWebhookRule(test::StorageFixture& fixture, const QString& word, const QString& target) {
    fixture.run([&](storage::StorageContext& context) {
        storage::StoredRule rule;
        rule.name = QStringLiteral("send");
        rule.definition.matchJson =
            QStringLiteral(R"({"version":1,"field":"title","op":"contains","value":"%1"})").arg(word);
        rule.definition.actionJson =
            QStringLiteral(R"({"version":1,"actions":[{"type":"webhook","arg":"%1"}]})").arg(target);
        qint64 id = 0;
        test::StorageFixture::check(storage::RuleRepository(context.db).insert(rule, &id));
        return id;
    });
}

SourceKind unknownKind() { return static_cast<SourceKind>(99); }

}  // namespace

TEST_CASE("A rule webhook leaves right after the commit that queued it", "[audit_services]") {
    test::StorageFixture fixture;
    test::LocalHttpFixture http;
    test::ScriptedRoute ok;
    ok.respond(200, "ok", "text/plain");
    http.route("/hook", ok);
    net::HttpFetcher fetcher(test::fixtureOptions());
    Keychain keychain;
    services::OutboxWorkerOptions options;
    options.allowLocalhostForTests = true;
    services::OutboxWorker worker(fixture.engine(), fetcher, fixture.settings(), &keychain,
                                  options);
    services::OutboxTarget target;
    target.id = QStringLiteral("team");
    target.name = QStringLiteral("Team");
    target.allowLocalhost = true;
    services::OutboxTargetSecrets secrets;
    secrets.url = http.url("/hook").toString();
    QString error;
    REQUIRE(worker.saveTarget(target, secrets, &error));

    services::IngestPipeline pipeline(fixture.engine(), nullptr, worker.ingestEnqueuer());
    QObject::connect(&pipeline, &services::IngestPipeline::webhooksQueued, &worker,
                     &services::OutboxWorker::drainNow);
    QSignalSpy queued(&pipeline, &services::IngestPipeline::webhooksQueued);
    QSignalSpy committed(&pipeline, &services::IngestPipeline::committed);
    worker.start();  // Nothing is due, so no timer is set.
    addWebhookRule(fixture, QStringLiteral("match"), QStringLiteral("team"));
    const qint64 feedId = subscribedFeed(fixture);

    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(feedId), rss(item("1", "a match"))))).ok);
    CHECK(queued.count() == 1);
    CHECK(committed.count() == 1);
    CHECK(test::waitFor([&] { return http.hits("/hook") == 1; }, 5'000 * test::kTimeScale));
    CHECK(test::waitFor(
        [&] {
            return scalar(fixture, QStringLiteral("SELECT COUNT(*) FROM outbox")) ==
                   QStringLiteral("0");
        },
        5'000 * test::kTimeScale));

    // Rules decided later, such as AI rules, send the same way.
    core::RuleOutcome late;
    late.webhookTargetKeys = {QStringLiteral("team")};
    const qint64 articleId =
        scalar(fixture, QStringLiteral("SELECT id FROM article")).toLongLong();
    REQUIRE(finished(pipeline.applyRuleOutcome({articleId}, late)).has_value());
    CHECK(queued.count() == 2);
    CHECK(test::waitFor([&] { return http.hits("/hook") == 2; }, 5'000 * test::kTimeScale));
    worker.stop();
}

TEST_CASE("The ingest enqueuer queues exactly one delivery per matching article",
          "[audit_services]") {
    test::StorageFixture fixture;
    test::LocalHttpFixture http;
    net::HttpFetcher fetcher(test::fixtureOptions());
    Keychain keychain;
    services::OutboxWorker worker(fixture.engine(), fetcher, fixture.settings(), &keychain);
    services::IngestPipeline pipeline(fixture.engine(), nullptr, worker.ingestEnqueuer());
    QSignalSpy queued(&pipeline, &services::IngestPipeline::webhooksQueued);
    // Two rules naming one target must not send an article twice.
    addWebhookRule(fixture, QStringLiteral("match"), QStringLiteral("team"));
    addWebhookRule(fixture, QStringLiteral("a match"), QStringLiteral("team"));

    // The first import of a subscription sends nothing.
    const qint64 fresh = fixture.addFeed(test::feedNamed(QStringLiteral("fresh")));
    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(fresh), rss(item("0", "a match"))))).ok);
    CHECK(queued.isEmpty());
    CHECK(scalar(fixture, QStringLiteral("SELECT COUNT(*) FROM outbox")) == QStringLiteral("0"));

    const qint64 feedId = fixture.addFeed(test::feedNamed(QStringLiteral("a")));
    test::execute(fixture, QStringLiteral("UPDATE feed SET last_success_at=%1").arg(kNow - 100));
    const QByteArray body =
        rss(item("1", "a match") + item("2", "something else") + item("3", "a match again"));
    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(feedId), body))).ok);
    CHECK(queued.count() == 1);
    CHECK(scalar(fixture, QStringLiteral("SELECT COUNT(*) FROM outbox")) == QStringLiteral("2"));
    // The same items again are not new.
    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(feedId), body))).ok);
    CHECK(queued.count() == 1);
    CHECK(scalar(fixture, QStringLiteral("SELECT COUNT(*) FROM outbox")) == QStringLiteral("2"));
}

TEST_CASE("Notification permission is asked at start and when notifications are switched on",
          "[audit_services]") {
    test::StorageFixture fixture;
    Notifications bridge;
    services::NotificationService service(fixture.engine(), fixture.settings(), &bridge);
    service.requestAuthorizationIfEnabled();
    CHECK(bridge.authorizationRequests == 1);  // On by default.

    fixture.settings().set(QStringLiteral("notifications.enabled"), false);
    service.requestAuthorizationIfEnabled();
    CHECK(bridge.authorizationRequests == 1);
    fixture.settings().set(QStringLiteral("notifications.dock_badge"), false);
    CHECK(bridge.authorizationRequests == 1);
    fixture.settings().set(QStringLiteral("notifications.enabled"), true);
    CHECK(bridge.authorizationRequests == 2);
}

TEST_CASE("Articles inside the per-feed limit rewrite the notification quietly",
          "[audit_services]") {
    test::StorageFixture fixture;
    Notifications bridge;
    services::NotificationService service(fixture.engine(), fixture.settings(), &bridge);
    qint64 now = kNow;
    service.setClock([&] { return now; }, [] { return QTime(14, 0); });
    const qint64 feedId = fixture.addFeed(test::feedNamed(QStringLiteral("a")));
    const auto add = [&](const QString& guid) {
        return test::addArticle(fixture, feedId, test::article(guid, guid));
    };
    // Lets the service finish its read and its write.
    const auto settle = [&] {
        for (int i = 0; i < 3; ++i) {
            fixture.run([](storage::StorageContext&) { return true; });
            QTest::qWait(20);
        }
    };
    const auto announce = [&](qint64 id) {
        service.articlesCommitted({feedId, false, {id}, {}, {}});
        settle();
    };

    announce(add(QStringLiteral("first")));
    REQUIRE(bridge.delivered.size() == 1);

    now += 60;
    const qint64 readMeanwhile = add(QStringLiteral("second"));
    announce(readMeanwhile);
    REQUIRE(bridge.delivered.size() == 2);
    CHECK(bridge.delivered[1].body == QStringLiteral("2 new articles"));
    CHECK(bridge.delivered[1].deepLinkUrl == QStringLiteral("tide://feed/%1").arg(feedId));

    test::execute(fixture,
                  QStringLiteral("UPDATE article SET is_read=1 WHERE id=%1").arg(readMeanwhile));
    now += 60;
    announce(add(QStringLiteral("third")));
    REQUIRE(bridge.delivered.size() == 3);
    // The one read since is no longer counted.
    CHECK(bridge.delivered[2].body == QStringLiteral("2 new articles"));
    CHECK(bridge.delivered[2].quiet);
    CHECK(scalar(fixture, QStringLiteral("SELECT COUNT(*) FROM article WHERE notified_at IS NULL "
                                         "AND is_read=0")) == QStringLiteral("0"));
}

TEST_CASE("Bluesky is not polled more often than every 15 minutes", "[audit_services]") {
    CHECK(services::minPollMinutes(SourceKind::Bluesky) == 15);
    Feed feed;
    feed.url = QStringLiteral("https://public.api.bsky.app/xrpc/x?actor=a.bsky.social");
    feed.sourceKind = SourceKind::Bluesky;
    const auto parsed =
        services::parseSource(feed, response(R"({"feed":[]})", feed.url), kNow);
    REQUIRE(parsed.ok());
    CHECK(parsed.feed.ttlMinutes == 15);
}

TEST_CASE("The YouTube adapter resolves channel ids, playlists and handles with a dot",
          "[audit_services]") {
    const QByteArray channel = "UCabcdefghij0123456789AB";
    test::LocalHttpFixture http;
    test::ScriptedRoute videos;
    videos.respond(200,
                   "<?xml version=\"1.0\"?><feed xmlns=\"http://www.w3.org/2005/Atom\">"
                   "<title>Videos</title><entry><id>yt:video:1</id><title>One</title></entry></feed>",
                   "application/atom+xml");
    http.route("/feeds/videos.xml?channel_id=" + channel, videos);
    http.route("/feeds/videos.xml?playlist_id=PL123", videos);
    test::ScriptedRoute page;
    page.respond(200, "<html><meta itemprop=\"channelId\" content=\"" + channel + "\"></html>",
                 "text/html");
    http.route("/@some.name", page);
    test::ScriptedRoute blank;
    blank.respond(200, "<html>nothing here</html>", "text/html");
    http.route("/@blank", blank);

    net::HttpFetcher fetcher(test::fixtureOptions());
    services::SourceOptions options;
    options.youTube = http.url("");
    services::YouTubeAdapter adapter(fetcher, options);
    const auto resolve = [&](const QString& input) {
        return finished(adapter.resolve({{QStringLiteral("channel"), input}}));
    };
    const QString byChannel = http.url("/feeds/videos.xml?channel_id=" + channel).toString();

    const auto byId = resolve(QString::fromLatin1(channel));
    REQUIRE(byId.ok());
    CHECK(byId.subscription.url == byChannel);
    CHECK(byId.subscription.kind == SourceKind::YouTube);
    CHECK(byId.preview.items.size() == 1);

    const auto playlist =
        resolve(QStringLiteral("https://www.youtube.com/playlist?list=PL123"));
    REQUIRE(playlist.ok());
    CHECK(playlist.subscription.url ==
          http.url("/feeds/videos.xml?playlist_id=PL123").toString());

    const auto handle = resolve(QStringLiteral("@some.name"));
    INFO(handle.error.toStdString());
    REQUIRE(handle.ok());
    CHECK(http.hits("/@some.name") == 1);
    CHECK(handle.subscription.url == byChannel);

    for (const char* failing : {"@blank", "@gone.away"}) {
        const auto result = resolve(QString::fromLatin1(failing));
        CHECK_FALSE(result.ok());
        CHECK(result.error.contains(QStringLiteral("youtube.com/channel/UC...")));
    }
}

TEST_CASE("A plain RSS source gives exactly what the feed parser gives", "[audit_services]") {
    const QByteArray body = rss(item("1", "First") + item("2", "Second"));
    const Feed feed = test::feedNamed(QStringLiteral("a"));
    const auto source = services::parseSource(feed, response(body, feed.url), kNow);
    HttpMeta meta;
    meta.finalUrl = QUrl(feed.url);
    meta.contentType = QStringLiteral("application/rss+xml");
    meta.fetchedAt = kNow;
    const auto direct = core::FeedParser::parse(body, meta);

    REQUIRE(source.ok());
    REQUIRE(direct.ok);
    CHECK(source.format == direct.format);
    CHECK(source.feed.title == direct.feed.title);
    CHECK(source.feed.siteUrl == direct.feed.siteUrl);
    CHECK(source.feed.description == direct.feed.description);
    CHECK(source.feed.iconUrl == direct.feed.iconUrl);
    CHECK(source.feed.ttlMinutes == direct.feed.ttlMinutes);
    REQUIRE(source.feed.items.size() == 2);
    REQUIRE(direct.feed.items.size() == 2);
    for (qsizetype i = 0; i < 2; ++i) {
        const ParsedItem& a = source.feed.items[i];
        const ParsedItem& b = direct.feed.items[i];
        CHECK(a.guid == b.guid);
        CHECK(a.url == b.url);
        CHECK(a.title == b.title);
        CHECK(a.author == b.author);
        CHECK(a.html == b.html);
        CHECK(a.summary == b.summary);
        CHECK(a.publishedAt == b.publishedAt);
        CHECK(a.enclosures.size() == b.enclosures.size());
    }
}

TEST_CASE("An unknown source kind is treated as a plain feed", "[audit_services]") {
    Feed feed = test::feedNamed(QStringLiteral("a"));
    feed.sourceKind = unknownKind();
    const auto parsed =
        services::parseSource(feed, response(rss(item("1", "t")), feed.url), kNow);
    REQUIRE(parsed.ok());
    CHECK(parsed.feed.items.size() == 1);
    CHECK(services::minPollMinutes(unknownKind()) == 0);

    // A spelling this build does not know, as a newer one might have stored.
    test::StorageFixture fixture;
    const qint64 id = fixture.addFeed(test::feedNamed(QStringLiteral("b")));
    test::execute(fixture, QStringLiteral("PRAGMA ignore_check_constraints=1"));
    test::execute(fixture, QStringLiteral("UPDATE feed SET source_kind='carrier_pigeon'"));
    test::execute(fixture, QStringLiteral("PRAGMA ignore_check_constraints=0"));
    CHECK(fixture.feed(id).sourceKind == SourceKind::Rss);
}

TEST_CASE("An empty feed is a successful fetch with no items", "[audit_services]") {
    test::StorageFixture fixture;
    services::IngestPipeline pipeline(fixture.engine(), nullptr);
    const qint64 feedId = fixture.addFeed(test::feedNamed(QStringLiteral("a")));
    const IngestOutcome outcome =
        finished(pipeline.ingest(jobFor(fixture.feed(feedId), rss({}))));
    CHECK(outcome.ok);
    CHECK(outcome.error.isEmpty());
    CHECK(scalar(fixture, QStringLiteral("SELECT COUNT(*) FROM article")) == QStringLiteral("0"));
    CHECK(scalar(fixture, QStringLiteral("SELECT item_count FROM fetch_log")) ==
          QStringLiteral("0"));
    CHECK(fixture.feed(feedId).lastSuccessAt == kNow);
}

TEST_CASE("100 rules over 500 items evaluate within 300 ms", "[audit_services]") {
    QVector<core::CompiledRule> rules;
    const char* fields[] = {"title", "content", "author"};
    for (int i = 0; i < 100; ++i) {
        core::RuleDefinition definition;
        definition.id = i + 1;
        definition.position = i;
        definition.matchJson =
            QStringLiteral(R"({"version":1,"field":"%1","op":"contains","value":"needle%2"})")
                .arg(QLatin1String(fields[i % 3]))
                .arg(i);
        definition.actionJson = QStringLiteral(R"({"version":1,"actions":[{"type":"star"}]})");
        const auto compiled = core::RuleCompiler::compile(definition);
        REQUIRE(compiled.ok());
        rules.append(*compiled.rule);
    }
    ParsedItem parsed;
    parsed.title = QStringLiteral("An ordinary headline about nothing in particular");
    parsed.author = QStringLiteral("Somebody");
    parsed.url = QUrl(QStringLiteral("https://example.com/post"));
    core::RuleArticleText text;
    text.plainText = QStringLiteral("Some ordinary words of an article body. ").repeated(50);
    text.wordCount = 350;
    core::RuleEvaluationContext context;
    context.feedId = 1;
    context.feedUrlHost = QStringLiteral("example.com");

    QElapsedTimer timer;
    timer.start();
    int matched = 0;
    for (int i = 0; i < 500; ++i) {
        matched += static_cast<int>(
            core::RuleEngine::evaluate(parsed, text, context, rules).matchedRuleIds.size());
    }
    const qint64 elapsed = timer.elapsed();
    CHECK(matched == 0);  // Every rule was tried on every item.
    INFO("elapsed ms: " << elapsed);
    CHECK(elapsed < 300 * test::kTimeScale);
}

}  // namespace tide
