// How much memory an oversize download costs the fetcher (T2.1 criterion a).
//
// The fetch runs in a child process of this binary. The fixture server, which holds its own send
// buffers, stays in the parent, so what the child's peak grows by is the fetcher's own cost.
#include <vector>
#include <algorithm>
#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QProcess>
#include <QProcessEnvironment>

#include <cstdio>

#include <mach/mach.h>
#include <sys/resource.h>

#include "net/http_fetcher.h"
#include "support/local_http_fixture.h"
#include "support/sanitizer.h"

namespace tide {
namespace {

constexpr qint64 kMiB = 1024 * 1024;
constexpr char kUrlVariable[] = "TIDE_TEST_FETCH_URL";
constexpr char kWarmUpVariable[] = "TIDE_TEST_WARM_UP_URL";

qint64 residentBytes() {
    mach_task_basic_info_data_t info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info),
                  &count) != KERN_SUCCESS) {
        return -1;
    }
    return static_cast<qint64>(info.resident_size);
}

// The highest resident size so far. macOS reports it in bytes.
qint64 peakResidentBytes() {
    rusage usage{};
    return getrusage(RUSAGE_SELF, &usage) == 0 ? static_cast<qint64>(usage.ru_maxrss) : -1;
}

}  // namespace

// Run only by the case below.
TEST_CASE("child: fetch one oversize body and print the memory it took", "[.][fetch_rss_child]") {
    const QString url = qEnvironmentVariable(kUrlVariable);
    if (url.isEmpty()) return;
    net::FetcherOptions options = test::fixtureOptions();
    net::HttpFetcher fetcher(options);
    const auto get = [&](const QString& address) {
        net::FetchRequest request;
        request.requestId = fetcher.nextRequestId();
        request.url = QUrl(address);
        request.lane = net::FetchLane::Interactive;
        return test::await(fetcher.fetch(request));
    };
    // A first small fetch loads the network stack, which is not part of the download's cost.
    REQUIRE(get(qEnvironmentVariable(kWarmUpVariable)).status == net::FetchStatus::Ok);

    const qint64 before = residentBytes();
    const net::FetchResult result = get(url);
    const qint64 peak = peakResidentBytes();
    std::printf("RESULT %d %lld %lld\n", static_cast<int>(result.status),
                static_cast<long long>(result.bytesRead), static_cast<long long>(peak - before));
}

TEST_CASE("a 25 MB body costs the fetcher less than 20 MB at its peak", "[fetch_streaming]") {
    if (test::kSanitized) SKIP("a sanitizer's allocator keeps freed blocks resident");
    test::LocalHttpFixture server;
    server.route("/small", test::ScriptedRoute().respond(200, "ok"));
    server.route("/big", test::ScriptedRoute().streamSize(25 * kMiB));

    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QLatin1String(kUrlVariable), server.url("/big").toString());
    environment.insert(QLatin1String(kWarmUpVariable), server.url("/small").toString());

    // Three processes, judged on the middle one: about 3 runs in 100 read several MiB high (up
    // to 24 MiB seen) for reasons outside the fetcher's own buffers.
    std::vector<double> growths;
    for (int run = 0; run < 3; ++run) {
        QProcess child;
        child.setProcessEnvironment(environment);
        child.start(QCoreApplication::applicationFilePath(),
                    {QStringLiteral("[fetch_rss_child]")});
        REQUIRE(child.waitForFinished(60'000));
        const QByteArray output = child.readAllStandardOutput();
        INFO(output.toStdString());
        REQUIRE(child.exitCode() == 0);

        const qsizetype at = output.indexOf("RESULT ");
        REQUIRE(at >= 0);
        const QList<QByteArray> fields = output.mid(at).split('\n').first().split(' ');
        REQUIRE(fields.size() == 4);
        CHECK(fields[1].toInt() == static_cast<int>(net::FetchStatus::TooLarge));
        CHECK(fields[2].toLongLong() <= 10 * kMiB + 512 * 1024);
        growths.push_back(static_cast<double>(fields[3].toLongLong()) / kMiB);
    }
    std::sort(growths.begin(), growths.end());
    const double growth = growths[1];
    WARN("peak resident growth of the fetching process: median " << growth << " MiB, worst "
                                                                 << growths.back() << " MiB");
    CHECK(growth < 20.0 * 1000 * 1000 / kMiB);  // 20 MB.
}

}  // namespace tide
