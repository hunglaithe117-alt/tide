// Settings that services read: a new value applies to the next use, without a restart
// (T5.6c a). The widgets and the app's own wiring are covered beside them.
#include <catch2/catch_test_macros.hpp>

#include <QDateTime>
#include <QSignalSpy>

#include "integration/area_helpers.h"
#include "net/http_fetcher.h"
#include "services/fetch_scheduler.h"
#include "services/ingest_pipeline.h"
#include "services/retention_service.h"

namespace tide {
namespace {

using test::finished;

const QByteArray kFeed =
    "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>T</title>"
    "<item><guid>1</guid><title>One</title></item></channel></rss>";

}  // namespace

TEST_CASE("a new default polling interval applies to the next fetch", "[live_settings]") {
    test::LocalHttpFixture http;
    http.route("/feed", test::ScriptedRoute().respond(200, kFeed, "application/rss+xml"));
    test::StorageFixture storage;
    net::HttpFetcher fetcher(test::fixtureOptions());
    services::IngestPipeline pipeline(storage.engine(), nullptr);
    constexpr qint64 kNow = 1'798'000'000;
    services::SchedulerOptions options;
    options.now = [] { return kNow; };
    options.random01 = [] { return 0.5; };  // No jitter.
    services::FetchScheduler scheduler(storage.engine(), fetcher, storage.settings(), pipeline,
                                       nullptr, std::move(options));
    Feed feed = test::feedNamed(QStringLiteral("a"));
    feed.url = http.url("/feed").toString();
    feed.urlKey = feed.url;
    const qint64 id = storage.addFeed(feed);

    QSignalSpy done(&scheduler, &services::FetchScheduler::feedFinished);
    for (const int minutes : {120, 600}) {
        REQUIRE(storage.settings().set(QStringLiteral("polling.default_interval_min"), minutes));
        const qsizetype before = done.size();
        scheduler.refresh({id});
        REQUIRE(test::waitFor([&] { return done.size() > before; }, 10'000 * test::kTimeScale));
        CHECK(storage.feed(id).nextFetchAt == kNow + minutes * 60);
    }
}

TEST_CASE("new retention limits apply to the next pass", "[live_settings]") {
    test::StorageFixture storage;
    constexpr qint64 kNow = 1'798'000'000;
    const qint64 feedId = storage.addFeed(test::feedNamed(QStringLiteral("a")));
    for (int i = 0; i < 5; ++i) {  // Unread and ten days old.
        storage::IngestArticle article =
            test::article(QString::number(i), QStringLiteral("Post"));
        article.publishedAt = kNow - 10 * 86400 - i;
        const qint64 id = test::addArticle(storage, feedId, article);
        test::execute(storage, QStringLiteral("UPDATE article SET fetched_at = %1 "
                                              "WHERE id = %2")
                                   .arg(article.publishedAt)
                                   .arg(id));
    }
    services::RetentionService retention(storage.engine());
    const auto doomed = [&](int perFeed, int global, int protectDays) {
        auto& settings = storage.settings();
        REQUIRE(settings.set(QStringLiteral("retention.per_feed_default"), perFeed));
        REQUIRE(settings.set(QStringLiteral("retention.global_max"), global));
        REQUIRE(settings.set(QStringLiteral("retention.protect_unread_days"), protectDays));
        const auto preview = finished(
            retention.dryRun(services::RetentionService::policyFromSettings(settings, kNow)));
        REQUIRE(preview.error.isEmpty());
        int count = preview.globalCandidateCount;
        for (const services::RetentionCandidate& feed : preview.feeds) {
            count += feed.candidateCount;
        }
        return count;
    };
    CHECK(doomed(1, 0, 30) == 0);  // Unread posts this young are kept...
    CHECK(doomed(1, 0, 5) == 4);   // ...until the protection is shortened.
    CHECK(doomed(0, 2, 5) == 3);
    CHECK(doomed(0, 0, 5) == 0);
}

}  // namespace tide
