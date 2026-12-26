// FetchScheduler against a local server and a real database: every outcome's effect on the feed
// row, and pausing around sleep and screen lock.
#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>

#include <cstdlib>
#include <memory>

#include "core/schedule_math.h"
#include "platform/interfaces/power_bridge.h"
#include "services/fetch_scheduler.h"
#include "storage/repositories/fetch_log_repository.h"
#include "storage/repositories/ingest.h"
#include "support/local_http_fixture.h"
#include "support/storage_fixture.h"

using namespace tide;
using namespace tide::services;
using namespace tide::test;

namespace {

constexpr qint64 kStart = 1'800'000'000;

// Stores one article per response. A body of "bad" stands for a feed that does not parse.
class StubIngestor : public IFeedIngestor {
public:
    explicit StubIngestor(storage::StorageEngine& engine) : engine_(engine) {}

    QFuture<IngestOutcome> ingest(IngestJob job) override {
        return engine_.submit(storage::StoragePriority::Background,
                              [job = std::move(job)](storage::StorageContext& context) {
            if (*job.response.body == "bad") {
                return IngestOutcome{false, QStringLiteral("Not a feed")};
            }
            storage::IngestRequest request;
            request.feedId = job.feed.id;
            request.fetchedAt = job.finishedAt;
            request.metadata.etag = job.response.etag;
            request.metadata.nextFetchAt = job.nextFetchAt(std::nullopt);
            request.fetchLog.httpStatus = job.response.httpStatus;
            storage::IngestArticle article;
            article.guid = QStringLiteral("g");
            article.title = QStringLiteral("t");
            article.hash = QStringLiteral("h");
            article.publishedAt = job.finishedAt;
            request.items.append(article);
            IngestDelta delta;
            StorageFixture::check(storage::IngestTransaction(context.db).ingest(request, &delta));
            return IngestOutcome{true, {}};
        });
    }

private:
    storage::StorageEngine& engine_;
};

class FakePower : public platform::IPowerAndActivityBridge {
public:
    bool isSystemSleeping() const override { return sleeping; }
    bool isScreenLocked() const override { return locked; }
    qint64 userIdleSeconds() const override { return idle; }
    void sleep() {
        sleeping = true;
        emit willSleep();
    }
    void wake() {
        sleeping = false;
        emit didWake();
    }
    void lock(bool on) {
        locked = on;
        emit screenLockChanged(on);
    }

    bool sleeping = false;
    bool locked = false;
    qint64 idle = 0;
};

struct Harness {
    explicit Harness(bool distinctPorts = false) : fetcher(fixtureOptions(distinctPorts)) {
        SchedulerOptions options;
        options.now = [this] { return now; };
        options.random01 = [] { return 0.5; };  // No jitter.
        options.wakeDelayMs = 50;
        scheduler = std::make_unique<FetchScheduler>(store.engine(), fetcher, store.settings(),
                                                     ingestor, &power, options);
    }

    qint64 addFeed(const QByteArray& path, qint64 due = kStart) {
        Feed feed;
        feed.url = server.url(path).toString();
        feed.nextFetchAt = due;
        return store.addFeed(feed);
    }

    // Runs one tick and waits until it has fetched `expected` feeds.
    void tickAndWait(int expected = 1) {
        QSignalSpy finished(scheduler.get(), &FetchScheduler::feedFinished);
        scheduler->tick();
        REQUIRE(waitFor([&] { return finished.size() >= expected; }));
    }

    // Moves the clock to when `feed` is due, then fetches it.
    void fetchWhenDue(qint64 id) {
        now = store.feed(id).nextFetchAt;
        tickAndWait();
    }

    QVector<storage::FetchLogRow> log(qint64 id) {
        return store.run([id](storage::StorageContext& context) {
            QVector<storage::FetchLogRow> rows;
            StorageFixture::check(storage::FetchLogRepository(context.db).recent(id, 50, &rows));
            return rows;
        });
    }

    // Lets queued work settle when nothing is expected to happen.
    void settle() {
        waitFor([] { return false; }, 150);
    }

    qint64 now = kStart;
    LocalHttpFixture server;
    StorageFixture store;
    net::HttpFetcher fetcher;
    StubIngestor ingestor{store.engine()};
    FakePower power;
    std::unique_ptr<FetchScheduler> scheduler;
};

}  // namespace

TEST_CASE("the pacing rules are exact without jitter and bounded with it",
          "[scheduler_transitions]") {
    CHECK(core::effectiveIntervalMinutes(std::nullopt, 30, std::nullopt) == 30);
    CHECK(core::effectiveIntervalMinutes(5, 30, std::nullopt) == 5);
    CHECK(core::effectiveIntervalMinutes(5, 30, 60) == 60);
    CHECK(core::effectiveIntervalMinutes(std::nullopt, 0, std::nullopt) == 1);
    CHECK(core::effectiveIntervalMinutes(std::nullopt, 30, 100'000) == 1440);
    CHECK(core::nextFetchAfterSuccess(0, 100, 0.0) == 5700);
    CHECK(core::nextFetchAfterSuccess(0, 100, 0.999999) == 6300);
    const qint64 ladder[] = {300, 600, 1800, 7200, 21600, 21600};
    for (int i = 0; i < 6; ++i) {
        CHECK(core::nextFetchAfterFailure(0, i + 1, 0.5) == ladder[i]);
        CHECK(core::nextFetchAfterFailure(0, i + 1, 0.0) == ladder[i] * 8 / 10);
    }
    CHECK(core::clampRetryAfter(1) == 60);
    CHECK(core::clampRetryAfter(1'000'000) == 86400);
}

TEST_CASE("a 200 stores articles and a following 304 stores none", "[scheduler_transitions]") {
    Harness h;
    h.server.route("/feed", ScriptedRoute().respond(200, "ok").conditional("\"v1\""));
    const qint64 id = h.addFeed("/feed");
    h.tickAndWait();
    Feed feed = h.store.feed(id);
    CHECK(feed.etag == QStringLiteral("\"v1\""));
    CHECK(feed.nextFetchAt == kStart + 30 * 60);
    CHECK(feed.lastFetchAt == kStart);

    h.fetchWhenDue(id);
    feed = h.store.feed(id);
    CHECK(h.server.requests().last().header("if-none-match") == "\"v1\"");
    CHECK(feed.errorCount == 0);
    CHECK(feed.lastFetchAt == h.now);
    CHECK(feed.nextFetchAt == h.now + 30 * 60);
    CHECK(feed.etag == QStringLiteral("\"v1\""));
    const auto log = h.log(id);
    REQUIRE(log.size() == 2);
    CHECK(log[0].httpStatus == 304);
    CHECK(log[0].itemCount == 0);
}

TEST_CASE("a permanent redirect moves the feed unless the target is taken",
          "[scheduler_transitions]") {
    Harness h;
    h.server.route("/new", ScriptedRoute().respond(200, "ok"));
    h.server.route("/old", ScriptedRoute().redirect(301, "/new"));
    h.server.route("/temp", ScriptedRoute().redirect(302, "/new"));
    h.server.route("/junk", ScriptedRoute().respond(200, "bad"));
    h.server.route("/tojunk", ScriptedRoute().redirect(301, "/junk"));
    const auto urlOf = [&](const char* path) { return h.server.url(path).toString(); };
    QSignalSpy conflict(h.scheduler.get(), &FetchScheduler::redirectConflict);

    const auto fetchNow = [&](qint64 id) {
        QSignalSpy finished(h.scheduler.get(), &FetchScheduler::feedFinished);
        h.scheduler->refresh({id});
        REQUIRE(waitFor([&] { return finished.size() == 1; }));
    };
    const qint64 temp = h.addFeed("/temp", kStart + 100);
    fetchNow(temp);
    CHECK(h.store.feed(temp).url == urlOf("/temp"));

    // A feed that moved to something that is no feed keeps its address.
    const qint64 toJunk = h.addFeed("/tojunk", kStart + 100);
    fetchNow(toJunk);
    CHECK(h.store.feed(toJunk).url == urlOf("/tojunk"));

    const qint64 old = h.addFeed("/old", kStart + 100);
    fetchNow(old);
    CHECK(waitFor([&] { return h.store.feed(old).url == urlOf("/new"); }));
    CHECK(h.store.feed(old).urlKey == core::canonicalUrlKey(urlOf("/new")));
    CHECK(conflict.isEmpty());

    h.server.route("/old2", ScriptedRoute().redirect(308, "/new"));
    const qint64 second = h.addFeed("/old2", kStart + 100);
    fetchNow(second);
    REQUIRE(waitFor([&] { return conflict.size() == 1; }));
    CHECK(conflict.first().at(0).toLongLong() == second);
    CHECK(conflict.first().at(1).toLongLong() == old);
    CHECK(h.store.feed(second).url == urlOf("/old2"));
}

TEST_CASE("a rate limit waits as told and is no strike", "[scheduler_transitions]") {
    Harness h;
    h.server.route("/429", ScriptedRoute().status(429).header("Retry-After", "120"));
    const qint64 id = h.addFeed("/429");
    h.tickAndWait();
    CHECK(h.store.feed(id).nextFetchAt == kStart + 120);
    CHECK(h.store.feed(id).errorCount == 0);
    CHECK(h.log(id).size() == 1);

    h.server.route("/429", ScriptedRoute().status(503).header("Retry-After", "1"));
    h.fetchWhenDue(id);
    CHECK(h.store.feed(id).nextFetchAt == h.now + 60);
    CHECK_FALSE(h.store.feed(id).disabled);
}

TEST_CASE("server errors back off and never turn the feed off", "[scheduler_transitions]") {
    Harness h;
    h.server.route("/500", ScriptedRoute().status(500));
    const qint64 id = h.addFeed("/500");
    const qint64 ladder[] = {300, 600, 1800, 7200, 21600, 21600};
    for (int i = 0; i < 6; ++i) {
        h.fetchWhenDue(id);
        const Feed feed = h.store.feed(id);
        CHECK(feed.nextFetchAt == h.now + ladder[i]);
        CHECK(feed.errorCount == i + 1);
        CHECK(feed.lastError == QStringLiteral("HTTP 500"));
        CHECK_FALSE(feed.disabled);
    }
    CHECK(h.log(id).size() == 6);

    h.server.route("/500", ScriptedRoute().respond(200, "ok"));
    h.fetchWhenDue(id);
    CHECK(h.store.feed(id).errorCount == 0);
    CHECK(h.store.feed(id).lastError.isEmpty());
}

TEST_CASE("a body that does not parse is a transient error with one log row",
          "[scheduler_transitions]") {
    Harness h;
    h.server.route("/bad", ScriptedRoute().respond(200, "bad"));
    const qint64 id = h.addFeed("/bad");
    h.tickAndWait();
    CHECK(h.store.feed(id).errorCount == 1);
    CHECK(h.store.feed(id).lastError == QStringLiteral("Not a feed"));
    CHECK(h.log(id).size() == 1);
}

TEST_CASE("410 turns a feed off at once, 404 on the third in a row", "[scheduler_transitions]") {
    Harness h;
    h.server.route("/410", ScriptedRoute().status(410));
    h.server.route("/404", ScriptedRoute().status(404));
    const qint64 gone = h.addFeed("/410");
    QSignalSpy off(h.scheduler.get(), &FetchScheduler::feedDisabled);
    h.tickAndWait();
    CHECK(h.store.feed(gone).disabled);
    CHECK(h.store.feed(gone).lastError == QStringLiteral("HTTP 410 Gone"));
    CHECK(off.size() == 1);

    const qint64 missing = h.addFeed("/404");
    for (int i = 1; i <= 3; ++i) {
        h.fetchWhenDue(missing);
        CHECK(h.store.feed(missing).disabled == (i == 3));
        CHECK(h.store.feed(missing).errorCount == i);
    }
    h.now += 1'000'000;
    h.scheduler->tick();
    h.settle();
    CHECK(h.server.hits("/404") == 3);
}

TEST_CASE("outages before a single 404 are not strikes", "[scheduler_transitions]") {
    Harness h;
    h.server.route("/f", ScriptedRoute().status(500));
    const qint64 id = h.addFeed("/f");
    for (int i = 0; i < 4; ++i) h.fetchWhenDue(id);
    h.server.route("/f", ScriptedRoute().status(404));
    h.fetchWhenDue(id);
    CHECK_FALSE(h.store.feed(id).disabled);
}

TEST_CASE("a manual refresh revives a feed and downloads it in full", "[scheduler_transitions]") {
    Harness h;
    h.server.route("/feed", ScriptedRoute().respond(200, "ok").conditional("\"v1\""));
    Feed feed;
    feed.url = h.server.url("/feed").toString();
    feed.etag = QStringLiteral("\"v1\"");
    feed.disabled = true;
    feed.errorCount = 3;
    feed.lastError = QStringLiteral("HTTP 404");
    const qint64 id = h.store.addFeed(feed);
    QSignalSpy finished(h.scheduler.get(), &FetchScheduler::feedFinished);
    h.scheduler->refresh({id});
    h.scheduler->refresh({id});  // A second press while it runs does nothing.
    REQUIRE(waitFor([&] { return finished.size() == 1; }));
    h.settle();
    CHECK(h.server.hits("/feed") == 1);
    CHECK(h.server.requests().first().headerCount("if-none-match") == 0);
    CHECK_FALSE(h.store.feed(id).disabled);
    CHECK(h.store.feed(id).errorCount == 0);
}

TEST_CASE("canceling a feed records nothing", "[scheduler_transitions]") {
    Harness h;
    h.server.route("/hang", ScriptedRoute().hangForever());
    const qint64 id = h.addFeed("/hang");
    QSignalSpy finished(h.scheduler.get(), &FetchScheduler::feedFinished);
    h.scheduler->tick();
    REQUIRE(waitFor([&] { return h.server.hits("/hang") == 1; }));
    CHECK(h.scheduler->isFetching(id));
    h.scheduler->cancelFeed(id);
    REQUIRE(waitFor([&] { return finished.size() == 1; }));
    CHECK(h.log(id).isEmpty());
    CHECK(h.store.feed(id).errorCount == 0);
    CHECK_FALSE(h.scheduler->isFetching(id));
}

TEST_CASE("a due time beyond any schedule is treated as due", "[scheduler_transitions]") {
    Harness h;
    h.server.route("/feed", ScriptedRoute().respond(200, "ok"));
    const qint64 id = h.addFeed("/feed", kStart + 365 * 86400);
    h.tickAndWait();
    CHECK(h.store.feed(id).nextFetchAt == kStart + 30 * 60);
}

TEST_CASE("nothing is fetched while the Mac sleeps, and wake-up is batched", "[scheduler_wake]") {
    Harness h;
    // Hosts are serialized with a 1 s gap, so only the number of dispatched feeds is checked.
    for (int i = 0; i < 45; ++i) h.addFeed("/f" + QByteArray::number(i));
    h.scheduler->start();
    REQUIRE(waitFor([&] { return h.scheduler->stats().inFlight == 20; }));

    h.power.sleep();
    REQUIRE(waitFor([&] { return h.scheduler->stats().inFlight == 0; }));
    CHECK(h.scheduler->stats().paused);
    for (int i = 0; i < 3; ++i) h.scheduler->tick();
    h.settle();
    CHECK(h.scheduler->stats().inFlight == 0);

    QSignalSpy started(h.scheduler.get(), &FetchScheduler::feedStarted);
    h.power.wake();
    CHECK(h.scheduler->stats().paused);  // Still inside the wake delay.
    REQUIRE(waitFor([&] { return started.size() >= 20; }));
    h.settle();
    CHECK(started.size() == 20);
}

TEST_CASE("a locked screen pauses only after ten idle minutes", "[scheduler_wake]") {
    Harness h;
    h.power.lock(true);
    h.power.idle = 599;
    CHECK_FALSE(h.scheduler->stats().paused);
    h.power.idle = 600;
    CHECK(h.scheduler->stats().paused);
    h.store.settings().set(QStringLiteral("polling.pause_on_lock_idle"), false);
    CHECK_FALSE(h.scheduler->stats().paused);
    h.store.settings().set(QStringLiteral("polling.pause_on_lock_idle"), true);
    h.power.lock(false);
    CHECK_FALSE(h.scheduler->stats().paused);
}

TEST_CASE("losing the network pauses the schedule without blaming feeds", "[scheduler_wake]") {
    Harness h;
    h.server.route("/dead", ScriptedRoute().closeConnections(1000));
    const qint64 id = h.addFeed("/dead");
    QSignalSpy finished(h.scheduler.get(), &FetchScheduler::feedFinished);
    h.scheduler->tick();
    REQUIRE(waitFor([&] { return h.server.hits("/dead") >= 1; }));
    h.scheduler->setOnline(false);
    REQUIRE(waitFor([&] { return finished.size() == 1; }));
    CHECK(h.store.feed(id).errorCount == 0);
    CHECK(h.scheduler->stats().paused);
}

TEST_CASE("a bulk import is fetched in batches of twenty", "[opml_pacing]") {
    CHECK(core::staggerNextFetch(19, kStart) == kStart);
    CHECK(core::staggerNextFetch(20, kStart) == kStart + 15);
    Harness h;
    for (int i = 0; i < 45; ++i) {
        h.addFeed("/f" + QByteArray::number(i), core::staggerNextFetch(i, kStart));
    }
    QSignalSpy started(h.scheduler.get(), &FetchScheduler::feedStarted);
    h.scheduler->tick();
    REQUIRE(waitFor([&] { return started.size() == 20; }));
    CHECK(h.scheduler->stats().dueNow == 20);
}

TEST_CASE("refreshing everything works through the backlog without ticks", "[opml_pacing]") {
    Harness h(true);
    std::vector<std::unique_ptr<LocalHttpFixture>> servers;
    for (int i = 0; i < 25; ++i) {
        servers.push_back(std::make_unique<LocalHttpFixture>());
        servers.back()->route("/f", ScriptedRoute().respond(200, "ok"));
        Feed feed;
        feed.url = servers.back()->url("/f").toString();
        feed.nextFetchAt = kStart + 1000;
        h.store.addFeed(feed);
    }
    QSignalSpy finished(h.scheduler.get(), &FetchScheduler::feedFinished);
    h.scheduler->refreshAll();
    REQUIRE(waitFor([&] { return finished.size() == 25; }));
    h.settle();
    CHECK(finished.size() == 25);
}
