// Ingest never waits for extraction (T6.4 f): 50 feeds of teasers are stored while the first page
// request is still unanswered, and each article's insert is announced before its extraction result.
#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>

#include "integration/area_helpers.h"
#include "net/http_fetcher.h"
#include "services/content_extractor.h"
#include "services/ingest_pipeline.h"
#include "storage/storage_engine.h"

namespace tide {
namespace {

using services::ContentExtractor;
using test::finished;
using test::scalar;

constexpr qint64 kNow = 1'798'000'000;
constexpr int kFeeds = 50;

QByteArray fullPage() {
    QByteArray html = "<html><head><title>T</title></head><body><article>";
    for (int i = 0; i < 20; ++i) {
        html += "<p>This sentence number " + QByteArray::number(i) +
                " carries, with commas, enough ordinary words to count.</p>";
    }
    return html + "</article></body></html>";
}

services::IngestJob teaserJob(const Feed& feed, const QByteArray& page, int number) {
    const QByteArray id = "t" + QByteArray::number(number);
    const QByteArray body =
        "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>News</title>"
        "<link>https://example.com/</link><description>d</description><item><guid>" + id +
        "</guid><title>Title " + id + "</title><link>" + page +
        "</link><description>A short teaser [...]</description></item></channel></rss>";
    services::IngestJob job;
    job.feed = feed;
    job.response.status = net::FetchStatus::Ok;
    job.response.httpStatus = 200;
    job.response.contentType = QStringLiteral("application/rss+xml");
    job.response.finalUrl = QUrl(feed.url);
    job.response.body = std::make_shared<const QByteArray>(body);
    job.response.bytesRead = body.size();
    job.startedAt = kNow - 1;
    job.finishedAt = kNow;
    return job;
}

}  // namespace

TEST_CASE("50 teaser feeds are all stored before any extraction result arrives",
          "[extraction]") {
    test::StorageFixture storage;
    test::LocalHttpFixture http;
    http.route("/page", test::ScriptedRoute().hangForever());
    net::HttpFetcher fetcher{test::fixtureOptions()};
    ContentExtractor extractor{storage.engine(), fetcher, storage.settings()};
    services::IngestPipeline pipeline(storage.engine(), nullptr);
    pipeline.addSink(&extractor);

    // What the views are told, in order.
    QVector<qint64> inserted;
    QVector<qint64> changedBeforeAllInserted;
    QVector<qint64> changed;
    QObject context;
    auto* deltas = storage.engine().storageSignals();
    QObject::connect(deltas, &storage::StorageSignals::articlesInserted, &context,
                     [&](const QVector<qint64>& ids) { inserted += ids; });
    QObject::connect(deltas, &storage::StorageSignals::articlesChanged, &context,
                     [&](const QVector<qint64>& ids) {
                         if (inserted.size() < kFeeds) changedBeforeAllInserted += ids;
                         changed += ids;
                     });
    QSignalSpy extracted(&extractor, &ContentExtractor::finished);

    const QByteArray page = http.url("/page").toEncoded();
    for (int i = 0; i < kFeeds; ++i) {
        const qint64 feedId =
            storage.addFeed(test::feedNamed(QStringLiteral("f%1").arg(i)));
        REQUIRE(finished(pipeline.ingest(teaserJob(storage.feed(feedId), page, i))).ok);
    }

    REQUIRE(test::waitFor([&] { return inserted.size() == kFeeds; },
                          5'000 * test::kTimeScale));
    REQUIRE(test::waitFor(
        [&] { return extractor.queuedCount() == kFeeds - 1 && http.hits("/page") == 1; },
        5'000 * test::kTimeScale));
    CHECK(extracted.isEmpty());
    CHECK(changedBeforeAllInserted.isEmpty());
    CHECK(scalar(storage, QStringLiteral(
                              "SELECT COUNT(*) FROM article WHERE extract_status=0 AND "
                              "extracted_html IS NULL")) == QString::number(kFeeds));

    // The site answers from now on: the results follow, as changes to rows already announced.
    const QVector<qint64> waiting{inserted.at(0), inserted.at(1)};
    extractor.stop();
    extracted.clear();
    http.route("/page", test::ScriptedRoute().respond(200, fullPage(), "text/html"));
    services::PostIngestEvent again;
    again.insertedIds = waiting;
    extractor.articlesCommitted(again);
    REQUIRE(test::waitFor([&] { return extracted.size() == 2 && changed.size() >= 2; },
                          15'000 * test::kTimeScale));
    for (const qint64 id : waiting) CHECK(changed.contains(id));
    CHECK(changedBeforeAllInserted.isEmpty());
    pipeline.removeSink(&extractor);
}

}  // namespace tide
