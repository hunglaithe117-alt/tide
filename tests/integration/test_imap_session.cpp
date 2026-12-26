#include <catch2/catch_test_macros.hpp>

#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFutureWatcher>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>

#include <atomic>
#include <memory>

#include "core/log.h"
#include "net/imap_session.h"
#include "support/local_imap_fixture.h"

using namespace tide::net;
using tide::test::LocalImapFixture;

namespace {

ImapSessionOptions testOptions(const LocalImapFixture& server) {
    ImapSessionOptions options;
    options.policy.allowLoopback = true;
    options.inactivityTimeoutMs = 5'000;
    options.hardTimeoutMs = 10'000;
    options.caCertificatesForTests = server.caCertificates();
    return options;
}

ImapRequest requestFor(const LocalImapFixture& server, quint32 uidValidity = 0,
                       quint32 lastUid = 0) {
    ImapRequest request;
    request.host = QStringLiteral("127.0.0.1");
    request.port = server.port();
    request.username = QStringLiteral("alice");
    request.password = QStringLiteral("s3cret");
    request.uidValidity = uidValidity;
    request.lastUid = lastUid;
    return request;
}

ImapFetchResult wait(const QFuture<ImapFetchResult>& future) {
    // An event loop rather than qWaitFor(), whose polling adds 10 ms to every network step.
    QEventLoop loop;
    QFutureWatcher<ImapFetchResult> watcher;
    QObject::connect(&watcher, &QFutureWatcherBase::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(20'000, &loop, &QEventLoop::quit);
    watcher.setFuture(future);
    if (!future.isFinished()) loop.exec();
    REQUIRE(future.isFinished());
    REQUIRE(future.resultCount() == 1);
    return future.result();
}

ImapFetchResult run(const ImapRequest& request, const ImapSessionOptions& options) {
    ImapSession session(options);
    return wait(session.fetchNew(request));
}

ImapFetchResult run(const LocalImapFixture& server, quint32 uidValidity = 0, quint32 lastUid = 0) {
    return run(requestFor(server, uidValidity, lastUid), testOptions(server));
}

void fill(LocalImapFixture& server, quint32 firstUid, quint32 count) {
    for (quint32 i = 0; i < count; ++i) {
        const quint32 uid = firstUid + i;
        server.messages.append({uid, "Subject: m" + QByteArray::number(uid) + "\r\n\r\nbody\r\n"});
    }
}

QVector<quint32> uidsOf(const ImapFetchResult& result) {
    QVector<quint32> uids;
    for (const ImapMessage& message : result.messages) uids.append(message.uid);
    return uids;
}

}  // namespace

TEST_CASE("test_first_visit_reads_the_mailbox_without_changing_it", "[imap_session]") {
    LocalImapFixture server;
    fill(server, 5, 3);
    const ImapFetchResult result = run(server);
    CHECK(result.status == ImapStatus::Ok);
    CHECK(result.errorMessage.isEmpty());
    CHECK(uidsOf(result) == QVector<quint32>{5, 6, 7});
    CHECK(result.messages.at(0).raw == server.messages.at(0).raw);
    CHECK(result.uidValidity == 100);
    CHECK(result.lastUid == 7);
    CHECK_FALSE(result.uidValidityChanged);
    CHECK_FALSE(result.moreAvailable);

    CHECK(server.verbs() == QList<QByteArray>{"LOGIN", "EXAMINE", "UID SEARCH", "UID FETCH",
                                              "UID FETCH", "UID FETCH", "UID FETCH", "LOGOUT"});
    for (const QByteArray& command : server.commands()) {
        CHECK_FALSE((command.contains("BODY") && !command.contains("BODY.PEEK[]")));
    }
}

TEST_CASE("test_later_visits_return_only_newer_messages", "[imap_session]") {
    LocalImapFixture server;
    fill(server, 5, 3);
    // "8:*" makes the server repeat message 7, which must not be delivered again.
    ImapFetchResult result = run(server, 100, 7);
    CHECK(result.status == ImapStatus::Ok);
    CHECK(result.messages.isEmpty());
    CHECK(result.lastUid == 7);
    CHECK(server.commands().at(2).endsWith("UID SEARCH UID 8:*"));

    fill(server, 8, 2);
    result = run(server, 100, 7);
    CHECK(uidsOf(result) == QVector<quint32>{8, 9});
    CHECK(result.lastUid == 9);
}

TEST_CASE("test_empty_mailbox_and_exhausted_uids", "[imap_session]") {
    LocalImapFixture server;
    ImapFetchResult result = run(server);
    CHECK(result.status == ImapStatus::Ok);
    CHECK(result.uidValidity == 100);
    CHECK(result.lastUid == 0);

    fill(server, 5, 1);
    result = run(server, 100, 4294967295U);
    CHECK(result.status == ImapStatus::Ok);
    CHECK(result.messages.isEmpty());
    CHECK(result.lastUid == 4294967295U);
}

TEST_CASE("test_uidvalidity_change_rereads_the_newest_messages", "[imap_session]") {
    LocalImapFixture server;
    server.uidValidity = 200;
    fill(server, 1, 80);
    const ImapFetchResult result = run(server, 100, 5'000);
    CHECK(result.status == ImapStatus::Ok);
    CHECK(result.uidValidityChanged);
    CHECK(result.uidValidity == 200);
    REQUIRE(result.messages.size() == 50);
    CHECK(result.messages.first().uid == 31);
    CHECK(result.messages.last().uid == 80);
    CHECK(result.lastUid == 80);
}

TEST_CASE("test_a_backlog_is_read_oldest_first_across_visits", "[imap_session]") {
    LocalImapFixture server;
    fill(server, 1, 8);
    ImapSessionOptions options = testOptions(server);
    options.maxMessages = 3;
    ImapFetchResult result = run(requestFor(server, 100, 1), options);
    CHECK(uidsOf(result) == QVector<quint32>{2, 3, 4});
    CHECK(result.moreAvailable);
    result = run(requestFor(server, 100, result.lastUid), options);
    CHECK(uidsOf(result) == QVector<quint32>{5, 6, 7});
    result = run(requestFor(server, 100, result.lastUid), options);
    CHECK(uidsOf(result) == QVector<quint32>{8});
    CHECK_FALSE(result.moreAvailable);
}

TEST_CASE("test_total_size_limit_pauses_the_visit", "[imap_session]") {
    LocalImapFixture server;
    for (quint32 uid = 1; uid <= 3; ++uid) server.messages.append({uid, QByteArray(400, 'x')});
    ImapSessionOptions options = testOptions(server);
    options.maxTotalBytes = 900;
    const ImapFetchResult result = run(requestFor(server), options);
    CHECK(result.status == ImapStatus::Ok);
    CHECK(uidsOf(result) == QVector<quint32>{1, 2});
    CHECK(result.lastUid == 2);
    CHECK(result.moreAvailable);
}

TEST_CASE("test_oversized_messages_are_stepped_over", "[imap_session]") {
    LocalImapFixture server;
    server.messages = {{1, "a"}, {2, QByteArray(5'000, 'x')}, {3, "c"}};
    ImapSessionOptions options = testOptions(server);
    options.maxMessageBytes = 1'000;
    const ImapFetchResult result = run(requestFor(server), options);
    CHECK(result.status == ImapStatus::Ok);
    CHECK(uidsOf(result) == QVector<quint32>{1, 3});
    CHECK(result.skippedMessages == 1);
    CHECK(result.lastUid == 3);
    CHECK_FALSE(server.commands().join('\n').contains("UID FETCH 2 "));
}

TEST_CASE("test_a_server_that_lies_about_size_cannot_exhaust_memory", "[imap_session]") {
    LocalImapFixture server;
    server.messages = {{1, "a"}, {2, "b", 10}, {3, "c"}};
    server.script = [](const QByteArray& command) -> std::optional<QByteArray> {
        if (!command.contains("UID FETCH 2 ")) return std::nullopt;
        return "* 2 FETCH (UID 2 BODY[] {4000000000}\r\nxxxx";
    };
    const ImapFetchResult first = run(server);
    CHECK(first.status == ImapStatus::Ok);
    CHECK(uidsOf(first) == QVector<quint32>{1});
    CHECK(first.skippedMessages == 1);
    CHECK(first.lastUid == 2);
    CHECK(first.moreAvailable);
    // The next visit is not stuck on the same message.
    CHECK(uidsOf(run(server, 100, first.lastUid)) == QVector<quint32>{3});
}

TEST_CASE("test_replies_split_into_tiny_pieces", "[imap_session]") {
    LocalImapFixture server;
    fill(server, 1, 2);
    server.writeChunkBytes = 3;
    const ImapFetchResult result = run(server);
    CHECK(result.status == ImapStatus::Ok);
    REQUIRE(result.messages.size() == 2);
    CHECK(result.messages.at(1).raw == server.messages.at(1).raw);
}

TEST_CASE("test_a_large_message_arrives_intact", "[imap_session]") {
    LocalImapFixture server;
    QByteArray raw;
    while (raw.size() < 3'000'000) raw += "line {5} " + QByteArray::number(raw.size()) + "\r\n";
    server.messages = {{1, raw}};
    const ImapFetchResult result = run(server);
    CHECK(result.status == ImapStatus::Ok);
    REQUIRE(result.messages.size() == 1);
    CHECK(result.messages.at(0).raw == raw);
}

TEST_CASE("test_unsolicited_flag_updates_are_ignored", "[imap_session]") {
    LocalImapFixture server;
    server.messages = {{1, "a"}, {2, "b"}};
    server.script = [](const QByteArray& command) -> std::optional<QByteArray> {
        if (!command.contains("UID FETCH 1 ")) return std::nullopt;
        return "* 2 FETCH (UID 2 BODY[] {5}\r\nwrong)\r\n* 9 EXISTS\r\n"
               "* 1 FETCH (UID 1 BODY[] {1}\r\na)\r\n* 1 FETCH (UID 1 FLAGS (\\Seen))\r\n"
               "%TAG% OK done\r\n";
    };
    const ImapFetchResult result = run(server);
    REQUIRE(result.messages.size() == 2);
    CHECK(result.messages.at(0).raw == "a");
    CHECK(result.messages.at(1).raw == "b");
}

TEST_CASE("test_special_credentials_and_mailbox_names_reach_the_server_intact", "[imap_session]") {
    LocalImapFixture server;
    fill(server, 1, 1);
    server.username = "hùng";
    server.password = "p\"a\\ss wörd";
    server.mailbox = "B&AOE-n tin";
    ImapRequest request = requestFor(server);
    request.username = QStringLiteral("hùng");
    request.mailbox = QStringLiteral("Bán tin");
    // The fixture splices literals into the command behind their "{n}" marker.
    server.script = [](const QByteArray& command) -> std::optional<QByteArray> {
        if (!command.contains(" LOGIN ")) return std::nullopt;
        CHECK(command.endsWith(" LOGIN {5}\r\nhùng {12}\r\np\"a\\ss wörd"));
        return "%TAG% OK\r\n";
    };
    request.password = QStringLiteral("p\"a\\ss wörd");
    CHECK(run(request, testOptions(server)).messages.size() == 1);
}

TEST_CASE("test_wrong_password_is_reported_and_never_logged", "[imap_session]") {
    const QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("tide.log"));
    tide::core::LogConfig config;
    config.filePath = path;
    config.level = tide::core::LogLevel::Trace;
    REQUIRE(tide::core::Logger::init(config));

    LocalImapFixture server;
    ImapRequest request = requestFor(server);
    request.password = QStringLiteral("hunter2-wrong");
    const ImapFetchResult result = run(request, testOptions(server));
    tide::core::Logger::shutdown();

    CHECK(result.status == ImapStatus::AuthError);
    CHECK_FALSE(result.errorMessage.contains(request.password));
    CHECK(server.verbs() == QList<QByteArray>{"LOGIN"});

    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly));
    const QByteArray log = file.readAll();
    CHECK(log.contains("auth_error"));
    CHECK_FALSE(log.contains("hunter2"));
    CHECK_FALSE(log.contains("alice"));
}

TEST_CASE("test_server_refusals_map_to_a_status", "[imap_session]") {
    LocalImapFixture server;
    fill(server, 1, 1);
    QByteArray target;
    QByteArray answer;
    server.script = [&](const QByteArray& command) -> std::optional<QByteArray> {
        if (command.contains(target)) return answer;
        return std::nullopt;
    };
    const auto statusFor = [&](const char* command, const char* reply) {
        target = command;
        answer = reply;
        const ImapFetchResult result = run(server, 100, 0);
        CHECK(result.uidValidity == 100);
        CHECK(result.lastUid == 0);
        CHECK_FALSE(result.errorMessage.isEmpty());
        return result.status;
    };
    CHECK(statusFor("LOGIN", "%TAG% NO [UNAVAILABLE] later\r\n") == ImapStatus::ServerError);
    CHECK(statusFor("LOGIN", "%TAG% BAD huh\r\n") == ImapStatus::ServerError);
    CHECK(statusFor("LOGIN", "WRONG OK\r\n") == ImapStatus::ProtocolError);
    CHECK(statusFor("EXAMINE", "%TAG% NO none\r\n") == ImapStatus::MailboxError);
    CHECK(statusFor("EXAMINE", "* 1 EXISTS\r\n%TAG% OK no uidvalidity\r\n") ==
          ImapStatus::ProtocolError);
    CHECK(statusFor("SEARCH", "* BYE going down\r\n") == ImapStatus::ServerError);
    CHECK(statusFor("SEARCH", "* SEARCH x\r\n") == ImapStatus::ProtocolError);
    CHECK(statusFor("SEARCH", "+ what\r\n") == ImapStatus::ProtocolError);

    target = "nothing";
    server.greeting = "HTTP/1.1 400 Bad Request\r\n";
    CHECK(run(server).status == ImapStatus::ProtocolError);
    server.greeting = "* BYE busy\r\n";
    CHECK(run(server).status == ImapStatus::ServerError);
}

TEST_CASE("test_a_failure_midway_keeps_what_was_read", "[imap_session]") {
    LocalImapFixture server;
    fill(server, 1, 3);
    server.script = [](const QByteArray& command) -> std::optional<QByteArray> {
        if (command.contains("UID FETCH 2 ")) return QByteArray();  // Hang.
        return std::nullopt;
    };
    ImapSessionOptions options = testOptions(server);
    options.inactivityTimeoutMs = 300;
    const ImapFetchResult result = run(requestFor(server), options);
    CHECK(result.status == ImapStatus::Timeout);
    CHECK(uidsOf(result) == QVector<quint32>{1});
    CHECK(result.uidValidity == 100);
    CHECK(result.lastUid == 1);
}

TEST_CASE("test_a_silent_logout_does_not_spoil_the_result", "[imap_session]") {
    LocalImapFixture server;
    fill(server, 1, 1);
    server.script = [](const QByteArray& command) -> std::optional<QByteArray> {
        if (command.contains("LOGOUT")) return QByteArray();
        return std::nullopt;
    };
    ImapSessionOptions options = testOptions(server);
    options.inactivityTimeoutMs = 300;
    const ImapFetchResult result = run(requestFor(server), options);
    CHECK(result.status == ImapStatus::Ok);
    CHECK(result.messages.size() == 1);
}

TEST_CASE("test_local_addresses_are_blocked_before_connecting", "[imap_session]") {
    LocalImapFixture server;
    ImapSessionOptions options = testOptions(server);
    options.policy.allowLoopback = false;
    ImapRequest request = requestFor(server);
    for (const char* host : {"127.0.0.1", "169.254.169.254", "10.0.0.1", "192.168.1.1", "::1",
                             "::ffff:127.0.0.1", "0.0.0.0", "localhost", "imap.localhost"}) {
        CAPTURE(host);
        request.host = QString::fromLatin1(host);
        const ImapFetchResult result = run(request, options);
        CHECK(result.status == ImapStatus::BlockedHost);
    }
    CHECK(server.connections() == 0);
}

TEST_CASE("test_unusable_requests_are_refused", "[imap_session]") {
    LocalImapFixture server;
    for (const char* host : {"", "a b", "host/path", "user@host"}) {
        CAPTURE(host);
        ImapRequest request = requestFor(server);
        request.host = QString::fromLatin1(host);
        CHECK(run(request, testOptions(server)).status == ImapStatus::InvalidRequest);
    }
    ImapRequest request = requestFor(server);
    request.username.clear();
    CHECK(run(request, testOptions(server)).status == ImapStatus::InvalidRequest);
    request = requestFor(server);
    request.password = QStringLiteral("a") + QChar::Null;
    CHECK(run(request, testOptions(server)).status == ImapStatus::InvalidRequest);
    CHECK(server.commands().isEmpty());

    ImapSession session(testOptions(server));
    CHECK(wait(session.fetchNew(requestFor(server))).status == ImapStatus::Ok);
    CHECK(wait(session.fetchNew(requestFor(server))).status == ImapStatus::InvalidRequest);
}

TEST_CASE("test_credentials_are_only_sent_to_a_verified_server", "[imap_session]") {
    LocalImapFixture server;
    ImapSessionOptions options = testOptions(server);

    // The system store does not know the test certificate.
    options.caCertificatesForTests.clear();
    CHECK(run(requestFor(server), options).status == ImapStatus::TlsError);

    // Trusted, but issued for another name.
    LocalImapFixture other(tide::test::makeImapTestIdentity("DNS:mail.example.com"));
    CHECK(run(requestFor(other), testOptions(other)).status == ImapStatus::TlsError);

    CHECK(server.commands().isEmpty());
    CHECK(other.commands().isEmpty());

    // The name is checked even though the socket connects to an address.
    ImapRequest byName = requestFor(server);
    byName.host = QStringLiteral("localhost");
    CHECK(run(byName, testOptions(server)).status == ImapStatus::Ok);
}

TEST_CASE("test_an_unreachable_server_is_a_network_error", "[imap_session]") {
    LocalImapFixture server;
    ImapRequest request = requestFor(server);
    {
        QTcpServer closed;
        REQUIRE(closed.listen(QHostAddress::LocalHost));
        request.port = closed.serverPort();
    }
    CHECK(run(request, testOptions(server)).status == ImapStatus::NetworkError);
}

TEST_CASE("test_a_silent_server_hits_the_deadline_without_blocking_the_thread", "[imap_session]") {
    LocalImapFixture server;
    server.greeting.clear();
    ImapSessionOptions options = testOptions(server);
    options.inactivityTimeoutMs = 1'000;

    QThread thread;
    QObject heart;
    std::atomic<int> beats{0};
    heart.moveToThread(&thread);
    auto session = std::make_unique<ImapSession>(options);
    session->moveToThread(&thread);
    thread.start();
    QMetaObject::invokeMethod(&heart, [&beats] {
        auto* timer = new QTimer;
        QObject::connect(timer, &QTimer::timeout, timer, [&beats] { ++beats; });
        QObject::connect(QThread::currentThread(), &QThread::finished, timer,
                         &QObject::deleteLater);
        timer->start(20);
    });

    QElapsedTimer elapsed;
    elapsed.start();
    const ImapFetchResult result = wait(session->fetchNew(requestFor(server)));
    CHECK(result.status == ImapStatus::Timeout);
    CHECK(elapsed.elapsed() >= 900);
    CHECK(elapsed.elapsed() < 5'000);
    CHECK(beats > 10);

    session.release()->deleteLater();
    thread.quit();
    REQUIRE(thread.wait(5'000));
}

TEST_CASE("test_a_dripping_server_hits_the_hard_deadline", "[imap_session]") {
    LocalImapFixture server;
    // Every byte resets the inactivity timer.
    server.greeting = "* OK " + QByteArray(100'000, 'x');
    server.writeChunkBytes = 1;
    ImapSessionOptions options = testOptions(server);
    options.inactivityTimeoutMs = 5'000;
    options.hardTimeoutMs = 500;
    QElapsedTimer elapsed;
    elapsed.start();
    CHECK(run(requestFor(server), options).status == ImapStatus::Timeout);
    CHECK(elapsed.elapsed() < 3'000);
}

TEST_CASE("test_cancel_and_destruction_resolve_the_future", "[imap_session]") {
    LocalImapFixture server;
    server.greeting.clear();
    ImapSession session(testOptions(server));
    const QFuture<ImapFetchResult> canceled = session.fetchNew(requestFor(server, 100, 7));
    REQUIRE(QTest::qWaitFor([&server] { return server.connections() == 1; }, 5'000));
    session.cancel();
    const ImapFetchResult result = wait(canceled);
    CHECK(result.status == ImapStatus::Canceled);
    CHECK(result.uidValidity == 100);
    CHECK(result.lastUid == 7);

    auto doomed = std::make_unique<ImapSession>(testOptions(server));
    const QFuture<ImapFetchResult> orphan = doomed->fetchNew(requestFor(server));
    doomed.reset();
    CHECK(wait(orphan).status == ImapStatus::Canceled);
}
