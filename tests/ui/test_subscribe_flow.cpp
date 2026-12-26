// T4.5b (a): from a site's address to a subscription that has its posts, through the Add Feed
// dialog, the real discovery, scheduler and ingest pipeline, against a local server.
#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>

#include "core/discovery_links.h"
#include "core/url.h"
#include "net/http_fetcher.h"
#include "services/feed_finder.h"
#include "services/fetch_scheduler.h"
#include "services/ingest_pipeline.h"
#include "services/library.h"
#include "support/local_http_fixture.h"
#include "ui/app_context.h"
#include "ui/dialogs/add_feed_dialog.h"
#include "ui/ui_test_support.h"

using namespace tide;
using test::countRows;
using test::settle;
using test::waitUntil;

TEST_CASE("a discovered feed is subscribed with its url key and fetched at once",
          "[subscribe_flow]") {
    test::StorageFixture storage;
    test::LocalHttpFixture http;
    http.route("/", test::ScriptedRoute().respond(
                        200,
                        "<html><head><link rel=\"alternate\" type=\"application/rss+xml\" "
                        "href=\"/posts.xml\"></head><body>Home</body></html>",
                        "text/html"));
    http.route("/posts.xml",
               test::ScriptedRoute().respond(
                   200,
                   "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>Site posts</title>"
                   "<item><guid>1</guid><title>One</title></item>"
                   "<item><guid>2</guid><title>Two</title></item></channel></rss>"));

    net::HttpFetcher fetcher{test::fixtureOptions()};
    const core::DiscoveryLinkExtractor links;
    services::FeedFinder finder(fetcher, links);
    services::IngestPipeline pipeline(storage.engine(), nullptr);
    // Never started: what is fetched here is only what subscribing asked for.
    services::FetchScheduler scheduler(storage.engine(), fetcher, storage.settings(), pipeline,
                                       nullptr);
    services::Library library(storage.engine(), &scheduler);

    ui::AppContext context;
    context.engine = &storage.engine();
    context.settings = &storage.settings();
    context.fetcher = &fetcher;
    context.feedFinder = &finder;
    context.scheduler = &scheduler;
    context.library = &library;
    ui::AddFeedDialog dialog(context);

    dialog.setInitialUrl(QString::fromLatin1(http.absolute("/")));
    QSignalSpy found(&dialog, &ui::AddFeedDialog::discoveryFinished);
    dialog.startDiscovery();
    REQUIRE(waitUntil([&] { return found.count() == 1; }));
    REQUIRE(dialog.candidateCount() == 1);
    CHECK(dialog.selectedFeedUrl() == QString::fromLatin1(http.absolute("/posts.xml")));
    const int hitsForDiscovery = http.hits("/posts.xml");

    QSignalSpy subscribed(&dialog, &ui::AddFeedDialog::feedSubscribed);
    dialog.subscribe();
    REQUIRE(waitUntil([&] { return subscribed.count() == 1; }));
    const Feed saved = storage.feed(subscribed.first().first().toLongLong());
    CHECK(saved.url == QString::fromLatin1(http.absolute("/posts.xml")));
    CHECK(saved.urlKey == core::canonicalUrlKey(saved.url));
    CHECK_FALSE(saved.urlKey.isEmpty());

    CHECK(waitUntil(
        [&] { return countRows(storage, "SELECT COUNT(*) FROM article") == 2; }, 10'000));
    CHECK(http.hits("/posts.xml") == hitsForDiscovery + 1);
    scheduler.stop();
    settle(storage);
}
