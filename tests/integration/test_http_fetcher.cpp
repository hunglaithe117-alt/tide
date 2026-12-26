// HttpFetcher against a local server: streaming cap, timeouts, compression, redirects and lanes.
#include <catch2/catch_test_macros.hpp>

#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>

#include <algorithm>
#include <memory>
#include <vector>

#include <mach/mach.h>

#include "core/log.h"
#include "net/http_fetcher.h"
#include "support/local_http_fixture.h"
#include "support/sanitizer.h"

using namespace tide;
using namespace tide::net;
using namespace tide::test;

namespace {

constexpr qint64 kMiB = 1024 * 1024;

qint64 residentBytes() {
    mach_task_basic_info info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count);
    return static_cast<qint64>(info.resident_size);
}

}  // namespace

TEST_CASE("a 25 MB body is cut off at the cap", "[fetch_streaming]") {
    LocalHttpFixture server;
    server.route("/big", ScriptedRoute().streamSize(25 * kMiB));
    HttpFetcher fetcher(fixtureOptions());
    const qint64 before = residentBytes();
    const FetchResult result = await(fetcher.fetch(server.request("/big")));
    CHECK(result.status == FetchStatus::TooLarge);
    CHECK(result.bytesRead <= 10 * kMiB + 512 * 1024);
    CHECK(result.body->isEmpty());
    // A sanitizer's allocator holds freed blocks back, so resident size says nothing there.
    if (!kSanitized) CHECK(residentBytes() - before < 40 * kMiB);
    CHECK(waitFor([&] { return server.openConnections() == 0; }));
}

TEST_CASE("a declared oversize body is refused before it is read", "[fetch_streaming]") {
    LocalHttpFixture server;
    server.route("/declared", ScriptedRoute().respond(200, "x").header("Content-Length", "99000000"));
    HttpFetcher fetcher(fixtureOptions());
    const FetchResult result = await(fetcher.fetch(server.request("/declared")));
    CHECK(result.status == FetchStatus::TooLarge);
    CHECK(result.bytesRead <= 1);
}

TEST_CASE("canceling mid-stream frees the slot and the socket", "[fetch_streaming]") {
    LocalHttpFixture server;
    server.route("/trickle", ScriptedRoute().trickle(50));
    HttpFetcher fetcher(fixtureOptions());
    FetchRequest request = server.request("/trickle");
    request.requestId = fetcher.nextRequestId();
    QFuture<FetchResult> future = fetcher.fetch(request);
    REQUIRE(waitFor([&] { return server.hits("/trickle") == 1; }));
    fetcher.cancel(request.requestId);
    CHECK(await(future).status == FetchStatus::Canceled);
    CHECK(fetcher.snapshot().activeInteractive == 0);
    CHECK(waitFor([&] { return server.openConnections() == 0; }));
}

TEST_CASE("cancel, abortAll and shutdown always resolve the future", "[fetch_streaming]") {
    LocalHttpFixture server;
    server.route("/hang", ScriptedRoute().hangForever());
    HttpFetcher fetcher(fixtureOptions());
    std::vector<QFuture<FetchResult>> futures;
    for (int i = 0; i < 10; ++i) futures.push_back(fetcher.fetch(server.request("/hang")));
    fetcher.abortAll();
    server.route("/ok", ScriptedRoute().respond(200, "later"));
    QFuture<FetchResult> later = fetcher.fetch(server.request("/ok"));
    for (auto& future : futures) CHECK(await(future).status == FetchStatus::Canceled);
    CHECK(await(later).status == FetchStatus::Ok);

    QFuture<FetchResult> pending = fetcher.fetch(server.request("/hang"));
    fetcher.shutdown();
    CHECK(await(pending).status == FetchStatus::Canceled);
    CHECK(await(fetcher.fetch(server.request("/ok"))).status == FetchStatus::Canceled);
}

TEST_CASE("a trickling server is stopped at the hard deadline", "[fetch_timeout]") {
    LocalHttpFixture server;
    server.route("/trickle", ScriptedRoute().trickle(200));
    HttpFetcher fetcher(fixtureOptions());
    FetchRequest request = server.request("/trickle");
    request.hardTimeoutMs = 1000;
    QElapsedTimer timer;
    timer.start();
    CHECK(await(fetcher.fetch(request)).status == FetchStatus::Timeout);
    CHECK(timer.elapsed() >= 950);
    CHECK(timer.elapsed() < 4000);
}

TEST_CASE("a silent server is stopped by the inactivity timeout", "[fetch_timeout]") {
    LocalHttpFixture server;
    server.route("/hang", ScriptedRoute().hangForever());
    FetcherOptions options = fixtureOptions();
    options.inactivityTimeoutMs = 300;
    HttpFetcher fetcher(options);
    CHECK(await(fetcher.fetch(server.request("/hang"))).status == FetchStatus::Timeout);
}

TEST_CASE("an HTTP/2 request with no answer is retried over HTTP/1.1", "[fetch_timeout]") {
    LocalHttpFixture server;
    ScriptedRoute script;
    script.respond(200, "ok").ignoreRequests(1);
    server.route("/silent-once", script);
    FetcherOptions options = fixtureOptions();
    options.inactivityTimeoutMs = 300 * kTimeScale;
    options.http2OverCleartextForTests = true;
    HttpFetcher fetcher(options);
    const FetchResult first = await(fetcher.fetch(server.request("/silent-once")));
    CHECK(first.status == FetchStatus::Ok);
    CHECK(*first.body == "ok");
    CHECK(await(fetcher.fetch(server.request("/silent-once"))).status == FetchStatus::Ok);

    const QList<RecordedRequest> requests = server.requests();
    REQUIRE(requests.size() == 3);
    CHECK(requests.at(0).header("upgrade") == "h2c");  // HTTP/2 was offered,
    CHECK(requests.at(1).header("upgrade").isEmpty());  // not on the retry,
    CHECK(requests.at(2).header("upgrade").isEmpty());  // nor to that host afterwards.

    // Redirects after the retry stay on HTTP/1.1: one deadline covers them all.
    LocalHttpFixture target;
    target.route("/feed", ScriptedRoute().respond(200, "moved"));
    ScriptedRoute moved;
    moved.redirect(301, target.absolute("/feed")).ignoreRequests(1);
    server.route("/moved", moved);
    FetcherOptions separate = options;
    separate.portInHostKeyForTests = true;
    HttpFetcher redirected(separate);
    CHECK(await(redirected.fetch(server.request("/moved"))).status == FetchStatus::Ok);
    REQUIRE(target.requests().size() == 1);
    CHECK(target.requests().at(0).header("upgrade").isEmpty());

    // A server that never answers still ends as a timeout, after the one retry.
    LocalHttpFixture other;
    other.route("/silent", ScriptedRoute().hangForever());
    HttpFetcher again(options);
    CHECK(await(again.fetch(other.request("/silent"))).status == FetchStatus::Timeout);
    CHECK(other.hits("/silent") == 2);
}

TEST_CASE("a connection closed before any response is retried once", "[fetch_timeout]") {
    LocalHttpFixture server;
    ScriptedRoute script;
    script.respond(200, "ok").closeConnections(1);
    server.route("/flaky", script);
    HttpFetcher fetcher(fixtureOptions());
    const FetchResult result = await(fetcher.fetch(server.request("/flaky")));
    CHECK(result.status == FetchStatus::Ok);
    CHECK(*result.body == "ok");

    server.route("/dead", ScriptedRoute().closeConnections(1000));
    CHECK(await(fetcher.fetch(server.request("/dead"))).status == FetchStatus::NetworkError);
}

TEST_CASE("gzip is decoded and the header is left to Qt", "[fetch_gzip]") {
    LocalHttpFixture server;
    const QByteArray plain = QByteArray("<rss>hello</rss>").repeated(500);
    server.route("/gzip", ScriptedRoute().gzip(plain));
    HttpFetcher fetcher(fixtureOptions());
    const FetchResult result = await(fetcher.fetch(server.request("/gzip")));
    REQUIRE(result.status == FetchStatus::Ok);
    CHECK(*result.body == plain);
    const RecordedRequest seen = server.requests().first();
    CHECK(seen.headerCount("accept-encoding") == 1);
    CHECK(seen.headerCount("user-agent") == 1);
    CHECK(seen.header("user-agent") == "Tide/0.1 (+local; macOS)");
    CHECK(seen.header("cookie").isEmpty());
}

TEST_CASE("a gzip bomb stops at the cap", "[fetch_gzip]") {
    LocalHttpFixture server;
    server.route("/bomb", ScriptedRoute().gzipBomb(200));
    HttpFetcher fetcher(fixtureOptions());
    const qint64 before = residentBytes();
    const FetchResult result = await(fetcher.fetch(server.request("/bomb")));
    CHECK(result.status == FetchStatus::TooLarge);
    CHECK(result.bytesRead <= 10 * kMiB + 512 * 1024);
    // Not under a sanitizer, whose quarantine keeps freed buffers resident.
    if (!kSanitized) CHECK(residentBytes() - before < 60 * kMiB);
}

TEST_CASE("permanent and temporary redirects are told apart", "[redirects]") {
    LocalHttpFixture server;
    server.route("/feed", ScriptedRoute().respond(200, "body"));
    server.route("/301", ScriptedRoute().redirect(301, "/feed"));
    server.route("/308", ScriptedRoute().redirect(308, "/feed"));
    server.route("/302", ScriptedRoute().redirect(302, "/feed"));
    server.route("/mixed", ScriptedRoute().redirect(301, "/302"));
    HttpFetcher fetcher(fixtureOptions());
    for (const char* path : {"/301", "/308"}) {
        const FetchResult result = await(fetcher.fetch(server.request(path)));
        CHECK(result.status == FetchStatus::Ok);
        CHECK(result.permanentRedirect);
        CHECK(result.finalUrl == server.url("/feed"));
    }
    CHECK_FALSE(await(fetcher.fetch(server.request("/302"))).permanentRedirect);
    CHECK_FALSE(await(fetcher.fetch(server.request("/mixed"))).permanentRedirect);
    CHECK_FALSE(await(fetcher.fetch(server.request("/feed"))).permanentRedirect);
}

TEST_CASE("a redirect loop ends after five hops", "[redirects]") {
    LocalHttpFixture server;
    server.route("/loop", ScriptedRoute().redirect(302, "/loop"));
    HttpFetcher fetcher(fixtureOptions());
    CHECK(await(fetcher.fetch(server.request("/loop"))).status == FetchStatus::TooManyRedirects);
    CHECK(server.hits("/loop") == 6);
}

TEST_CASE("redirects to forbidden targets are blocked", "[redirects]") {
    LocalHttpFixture server;
    HttpFetcher fetcher(fixtureOptions());
    for (const char* target :
         {"file:///etc/passwd", "data:text/html,x", "ftp://example.com/", "http://169.254.169.254/",
          "http://10.0.0.1/", "http://[fe80::1]/"}) {
        INFO(target);
        server.route("/r", ScriptedRoute().redirect(302, target));
        CHECK(await(fetcher.fetch(server.request("/r"))).status == FetchStatus::BlockedUrl);
    }
}

TEST_CASE("production options refuse the loopback server", "[redirects]") {
    LocalHttpFixture server;
    server.route("/ok", ScriptedRoute().respond(200, "ok"));
    HttpFetcher fetcher;
    CHECK(await(fetcher.fetch(server.request("/ok"))).status == FetchStatus::BlockedUrl);

    FetchRequest misuse = server.request("/ok");
    misuse.allowLocalhost = true;
    CHECK(await(fetcher.fetch(misuse)).status == FetchStatus::BlockedUrl);
    CHECK(server.hits("/ok") == 0);

    FetchRequest ai = misuse;
    ai.kind = FetchKind::Ai;
    CHECK(await(fetcher.fetch(ai)).status == FetchStatus::Ok);
    // "localhost" goes through the resolver instead of the literal check.
    ai.url.setHost(QStringLiteral("localhost"));
    CHECK(await(fetcher.fetch(ai)).status == FetchStatus::Ok);
}

TEST_CASE("credentials and validators stay on their origin", "[redirects]") {
    LocalHttpFixture origin;
    LocalHttpFixture other;
    other.route("/feed", ScriptedRoute().respond(200, "ok"));
    origin.route("/feed", ScriptedRoute().respond(200, "ok"));
    origin.route("/away", ScriptedRoute().redirect(302, other.absolute("/feed")));
    origin.route("/same", ScriptedRoute().redirect(302, "/feed"));
    HttpFetcher fetcher(fixtureOptions());
    for (const char* path : {"/away", "/same"}) {
        FetchRequest request = origin.request(path);
        request.etag = QStringLiteral("\"v1\"");
        request.extraHeaders = {{"Authorization", "Bearer secret"}};
        CHECK(await(fetcher.fetch(request)).status == FetchStatus::Ok);
    }
    CHECK(origin.requests().first().header("authorization") == "Bearer secret");
    CHECK(origin.requests().last().header("authorization") == "Bearer secret");
    REQUIRE(other.requests().size() == 1);
    CHECK(other.requests().first().headerCount("authorization") == 0);
    CHECK(other.requests().first().headerCount("if-none-match") == 0);
}

TEST_CASE("a redirected webhook delivery is an error, not a silent GET", "[redirects]") {
    LocalHttpFixture server;
    server.route("/target", ScriptedRoute().respond(200, "ok"));
    server.route("/302", ScriptedRoute().redirect(302, "/target"));
    server.route("/307", ScriptedRoute().redirect(307, "/target"));
    HttpFetcher fetcher(fixtureOptions());
    FetchRequest request = server.request("/302");
    request.kind = FetchKind::Outbox;
    request.method = "POST";
    request.postBody = "{\"a\":1}";
    CHECK(await(fetcher.fetch(request)).status == FetchStatus::HttpError);
    CHECK(server.hits("/target") == 0);
    request.url = server.url("/307");
    CHECK(await(fetcher.fetch(request)).status == FetchStatus::Ok);
    CHECK(server.requests().last().method == "POST");
    CHECK(server.requests().last().body == "{\"a\":1}");
}

TEST_CASE("status codes and headers reach the result", "[http_scenarios]") {
    LocalHttpFixture server;
    server.route("/feed", ScriptedRoute().respond(200, "body").conditional("\"v1\""));
    server.route("/429", ScriptedRoute().status(429).header("Retry-After", "120"));
    server.route("/410", ScriptedRoute().status(410));
    server.route("/500", ScriptedRoute().respond(500, "why", "text/plain"));
    HttpFetcher fetcher(fixtureOptions());

    const FetchResult first = await(fetcher.fetch(server.request("/feed")));
    CHECK(first.status == FetchStatus::Ok);
    CHECK(first.etag == QStringLiteral("\"v1\""));
    CHECK(first.contentType == QStringLiteral("application/rss+xml"));
    FetchRequest again = server.request("/feed");
    again.etag = first.etag;
    const FetchResult second = await(fetcher.fetch(again));
    CHECK(second.status == FetchStatus::NotModified);
    CHECK(second.httpStatus == 304);

    const FetchResult limited = await(fetcher.fetch(server.request("/429")));
    CHECK(limited.status == FetchStatus::HttpError);
    CHECK(limited.httpStatus == 429);
    CHECK(limited.retryAfterSeconds == 120);
    CHECK(await(fetcher.fetch(server.request("/410"))).httpStatus == 410);
    const FetchResult broken = await(fetcher.fetch(server.request("/500")));
    CHECK(broken.httpStatus == 500);
    CHECK(*broken.body == "why");
    CHECK_FALSE(broken.errorMessage.contains(QStringLiteral("127.0.0.1")));
}

TEST_CASE("hung background servers do not delay an interactive fetch", "[lane_isolation]") {
    HttpFetcher fetcher(fixtureOptions(true));
    std::vector<std::unique_ptr<LocalHttpFixture>> hung;
    std::vector<QFuture<FetchResult>> futures;
    for (int i = 0; i < 7; ++i) {
        hung.push_back(std::make_unique<LocalHttpFixture>());
        hung.back()->route("/hang", ScriptedRoute().hangForever());
        futures.push_back(fetcher.fetch(hung.back()->request("/hang", FetchLane::Background)));
    }
    REQUIRE(waitFor([&] {
        const FetcherSnapshot snapshot = fetcher.snapshot();
        return snapshot.activeBackground == 6 && snapshot.queued == 1;
    }));

    LocalHttpFixture fast;
    fast.route("/ok", ScriptedRoute().respond(200, "ok"));
    std::vector<qint64> elapsed;
    for (int i = 0; i < 20; ++i) {
        QElapsedTimer timer;
        timer.start();
        REQUIRE(await(fetcher.fetch(fast.request("/ok"))).status == FetchStatus::Ok);
        elapsed.push_back(timer.elapsed());
    }
    std::sort(elapsed.begin(), elapsed.end());
    CHECK(elapsed[18] < 100);

    fetcher.abortAll();
    for (auto& future : futures) CHECK(await(future).status == FetchStatus::Canceled);
    CHECK(fetcher.snapshot().activeHosts.isEmpty());
}

TEST_CASE("background requests to one host are a second apart", "[lane_isolation]") {
    LocalHttpFixture server;
    server.route("/ok", ScriptedRoute().respond(200, "ok"));
    HttpFetcher fetcher(fixtureOptions());
    auto a = fetcher.fetch(server.request("/ok", FetchLane::Background));
    auto b = fetcher.fetch(server.request("/ok", FetchLane::Background));
    CHECK(await(a).status == FetchStatus::Ok);
    CHECK(await(b).status == FetchStatus::Ok);
    const auto requests = server.requests();
    REQUIRE(requests.size() == 2);
    CHECK(requests[1].atMs - requests[0].atMs >= 950);
}

TEST_CASE("a redirect releases the first host's slot", "[lane_isolation]") {
    LocalHttpFixture first;
    LocalHttpFixture second;
    first.route("/go", ScriptedRoute().redirect(302, second.absolute("/hang")));
    second.route("/hang", ScriptedRoute().hangForever());
    HttpFetcher fetcher(fixtureOptions(true));
    auto future = fetcher.fetch(first.request("/go", FetchLane::Background));
    REQUIRE(waitFor([&] { return second.hits("/hang") == 1; }));
    CHECK(fetcher.snapshot().activeHosts
          == QStringList{QStringLiteral("127.0.0.1:%1").arg(second.port())});
    fetcher.abortAll();
    await(future);
}

TEST_CASE("a webhook address never reaches the log", "[http_scenarios]") {
    QTemporaryDir dir;
    core::LogConfig config;
    config.filePath = dir.filePath("net.log");
    config.level = core::LogLevel::Debug;
    REQUIRE(core::Logger::init(config));

    LocalHttpFixture server;
    server.route("/botSECRET/sendMessage", ScriptedRoute().respond(200, "{}"));
    FetchRequest request = server.request("/botSECRET/sendMessage");
    request.kind = FetchKind::Outbox;
    request.method = "POST";
    {
        HttpFetcher fetcher(fixtureOptions());
        CHECK(await(fetcher.fetch(request)).status == FetchStatus::Ok);
    }
    core::Logger::shutdown();

    QFile log(config.filePath);
    REQUIRE(log.open(QIODevice::ReadOnly));
    const QByteArray text = log.readAll();
    CHECK(text.contains("url=http://127.0.0.1"));
    CHECK_FALSE(text.contains("SECRET"));
}
