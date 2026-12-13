// 01 §7 — the lock is exclusive and released, a dead process's lock is reclaimed, the socket
// name is stable per data directory, and a launch argument round-trips from a second client to
// the primary's NavigationRouter.
//
// The cross-process case is proven in-process on purpose: QLockFile is a file + O_EXCL + flock,
// and QLocalServer/QLocalSocket are OS sockets, so a second guard in this process takes the same
// code paths a second Tide would. A QProcess launch of tide_app would only add the argument
// plumbing that the same test already covers through forward(), and phase 4 is where a primary
// stays alive to receive it.
#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <functional>
#include <string>
#include <vector>

#include "services/navigation_router.h"
#include "services/single_instance.h"

using tide::services::NavigationKind;
using tide::services::NavigationRequest;
using tide::services::NavigationRouter;
using tide::services::SingleInstanceGuard;

namespace {

QCoreApplication* testApplication() {
    if (QCoreApplication::instance() == nullptr) {
        static int argumentCount = 1;
        static char applicationName[] = "tide_tests";
        static char* arguments[] = {applicationName, nullptr};
        static QCoreApplication application(argumentCount, arguments);
        Q_UNUSED(application);
    }
    return QCoreApplication::instance();
}

class RecordingRouter final : public NavigationRouter {
public:
    void navigate(const NavigationRequest& request) override { requests.push_back(request); }

    std::vector<NavigationRequest> requests;
};

bool waitFor(const std::function<bool()>& predicate, int timeoutMs = 3000) {
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeoutMs) QTest::qWait(10);
    return predicate();
}

// Above macOS's PID_MAX (99998 by default), so kill(2) reports ESRCH and QLockFile's PID check
// concludes the owner is gone.
constexpr qint64 kDeadPid = 4194303;

// The lock file QLockFile 6.12 writes: pid, app name, host name, host id, boot id. The host id
// and boot id are left empty, so "same machine" falls back to the host name and the dead PID is
// the only staleness signal this fixture carries.
QByteArray lockFileContents(qint64 pid) {
    return QByteArray::number(pid) + '\n' + QByteArray("tide_tests") + '\n'
         + QSysInfo::machineHostName().toUtf8() + "\n\n\n";
}

QString readSourceFile(const QString& relativePath) {
    QFile file(QDir(QString::fromUtf8(TIDE_SOURCE_DIR)).filePath(relativePath));
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    return QString::fromUtf8(file.readAll());
}

}  // namespace

TEST_CASE("test_single_instance_lock_is_exclusive_until_released", "[single_instance]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    SingleInstanceGuard primary(dir.path());
    REQUIRE(primary.acquire() == SingleInstanceGuard::Acquisition::Primary);
    CHECK(primary.hasLock());
    CHECK(primary.isListening());
    CHECK(QFile::exists(primary.lockPath()));

    {
        SingleInstanceGuard second(dir.path());
        CHECK(second.acquire() == SingleInstanceGuard::Acquisition::Secondary);
        CHECK_FALSE(second.hasLock());
    }
    // The losing instance must not have removed the winner's lock file on its way out.
    CHECK(QFile::exists(primary.lockPath()));

    primary.release();
    CHECK_FALSE(primary.hasLock());
    CHECK_FALSE(QFile::exists(primary.lockPath()));

    // The next launch — the second `--smoke` run in a row — starts unlocked.
    SingleInstanceGuard next(dir.path());
    CHECK(next.acquire() == SingleInstanceGuard::Acquisition::Primary);
}

TEST_CASE("test_single_instance_reclaims_a_lock_left_by_a_dead_process", "[single_instance]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    QFile stale(dir.filePath(QStringLiteral("tide.lock")));
    REQUIRE(stale.open(QIODevice::WriteOnly));
    REQUIRE(stale.write(lockFileContents(kDeadPid)) > 0);
    stale.close();

    SingleInstanceGuard guard(dir.path());
    CHECK(guard.acquire() == SingleInstanceGuard::Acquisition::Primary);
}

TEST_CASE("test_single_instance_reclaims_a_socket_file_left_by_a_crash", "[single_instance]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    SingleInstanceGuard guard(dir.path());
    // QLocalServer places a relative name under QDir::tempPath(). A regular file there is what a
    // killed process leaves behind, and bind(2) refuses the name until it is removed.
    const QString socketPath = QDir(QDir::tempPath()).filePath(guard.socketName());
    QFile stale(socketPath);
    REQUIRE(stale.open(QIODevice::WriteOnly));
    stale.write("stale");
    stale.close();

    CHECK(guard.acquire() == SingleInstanceGuard::Acquisition::Primary);
    CHECK(guard.isListening());
}

TEST_CASE("test_single_instance_socket_name_is_stable_per_data_directory", "[single_instance]") {
    QTemporaryDir first;
    QTemporaryDir second;
    REQUIRE(first.isValid());
    REQUIRE(second.isValid());

    const QString name = SingleInstanceGuard::socketNameFor(first.path());
    CHECK(name == SingleInstanceGuard::socketNameFor(first.path()));
    CHECK(name != SingleInstanceGuard::socketNameFor(second.path()));

    // tide-ipc-<uid>-<sha256(canonicalDataDir).left(12)>: the uid separates macOS users, the
    // digest separates data directories. The whole name must fit macOS's sun_path budget.
    const QRegularExpression shape(QStringLiteral(R"(^tide-ipc-\d+-[0-9a-f]{12}$)"));
    CHECK(shape.match(name).hasMatch());
    CHECK(name.size() <= 104);

    // A second spelling of the same directory (a symlink) must resolve to the same instance.
    QTemporaryDir holder;
    REQUIRE(holder.isValid());
    const QString link = holder.filePath(QStringLiteral("data-link"));
    REQUIRE(QFile::link(first.path(), link));
    CHECK(SingleInstanceGuard::socketNameFor(link) == name);
}

TEST_CASE("test_single_instance_socket_name_is_canonical_before_and_after_creation",
          "[single_instance]") {
    QTemporaryDir holder;
    REQUIRE(holder.isValid());

    // The directory is created before it is hashed, so a name computed while the data dir does
    // not exist yet still matches the one computed after someone else created it.
    const QString nested = holder.filePath(QStringLiteral("a/b/data"));
    const QString beforeCreation = SingleInstanceGuard::socketNameFor(nested);
    CHECK(QFileInfo(nested).isDir());
    CHECK(beforeCreation == SingleInstanceGuard::socketNameFor(nested));

    // $TMPDIR may itself run through a symlink (/tmp -> /private/tmp on macOS): the two
    // spellings of one directory must hash to one name, or two processes disagree.
    const QString temp = QDir::tempPath();
    const QString tempBefore = SingleInstanceGuard::socketNameFor(temp);
    REQUIRE(QDir().mkpath(temp));
    CHECK(tempBefore == SingleInstanceGuard::socketNameFor(temp));

    const QFileInfo link(QStringLiteral("/tmp"));
    if (link.isSymLink()) {
        CHECK(SingleInstanceGuard::socketNameFor(QStringLiteral("/tmp"))
              == SingleInstanceGuard::socketNameFor(QStringLiteral("/private/tmp")));
    }
}

TEST_CASE("test_single_instance_forwards_deep_links_and_activation_to_the_router",
          "[single_instance]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    RecordingRouter router;
    SingleInstanceGuard primary(dir.path());
    primary.setRouter(&router);
    REQUIRE(primary.acquire() == SingleInstanceGuard::Acquisition::Primary);

    auto launch = [&dir](const QString& argument) {
        SingleInstanceGuard secondary(dir.path());
        REQUIRE(secondary.acquire() == SingleInstanceGuard::Acquisition::Secondary);
        return secondary.forward(argument);
    };

    SECTION("tide://article/42") {
        REQUIRE(launch(QStringLiteral("tide://article/42")));
        REQUIRE(waitFor([&router] { return router.requests.size() == 1; }));
        CHECK(router.requests.at(0).kind == NavigationKind::Article);
        CHECK(router.requests.at(0).articleId == 42);
        CHECK(primary.lastRequest().has_value());
    }

    SECTION("an .opml path") {
        const QString path = dir.filePath(QStringLiteral("feeds.opml"));
        QFile opml(path);
        REQUIRE(opml.open(QIODevice::WriteOnly));
        opml.write("<opml version=\"2.0\"/>");
        opml.close();

        REQUIRE(launch(path));
        REQUIRE(waitFor([&router] { return router.requests.size() == 1; }));
        CHECK(router.requests.at(0).kind == NavigationKind::ImportOpml);
        CHECK(router.requests.at(0).opmlPath == path);
    }

    SECTION("no argument means ACTIVATE") {
        REQUIRE(launch(QString()));
        REQUIRE(waitFor([&router] { return router.requests.size() == 1; }));
        CHECK(router.requests.at(0).kind == NavigationKind::Activate);
    }
}

TEST_CASE("test_single_instance_forward_reports_a_primary_that_closes_early", "[single_instance]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    const QString name = SingleInstanceGuard::socketNameFor(dir.path());
    QLocalServer::removeServer(name);
    QLocalServer server;
    REQUIRE(server.listen(name));
    // Accept and abort without reading. An argument larger than the socket buffer cannot be
    // written, so forward() must report the failed hand-off instead of a silent success.
    QObject::connect(&server, &QLocalServer::newConnection, &server, [&server] {
        while (QLocalSocket* peer = server.nextPendingConnection()) {
            peer->abort();
            peer->deleteLater();
        }
    });

    SingleInstanceGuard secondary(dir.path());
    const QString padding(4 * 1024 * 1024, QLatin1Char('x'));
    const QString oversized = QStringLiteral("tide://article/42?pad=") + padding;
    CHECK_FALSE(secondary.forward(oversized));
}

TEST_CASE("test_single_instance_drops_an_oversized_launch_argument", "[single_instance]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    RecordingRouter router;
    SingleInstanceGuard primary(dir.path());
    primary.setRouter(&router);
    REQUIRE(primary.acquire() == SingleInstanceGuard::Acquisition::Primary);

    QLocalSocket peer;
    peer.connectToServer(primary.socketName());
    REQUIRE(peer.waitForConnected(2000));
    // A valid deep link padded past the cap: trimming the surplus and routing it would accept a
    // launch argument the primary never agreed to.
    const QByteArray padded = QByteArray("tide://article/42") + QByteArray(64 * 1024, ' ');
    peer.write(padded);
    peer.waitForBytesWritten(2000);
    peer.disconnectFromServer();

    QTest::qWait(200);
    CHECK(router.requests.empty());
    CHECK_FALSE(primary.lastRequest().has_value());
    CHECK(primary.isListening());

    // The oversized connection was dropped, not fatal: the next launch argument still routes.
    SingleInstanceGuard secondary(dir.path());
    REQUIRE(secondary.acquire() == SingleInstanceGuard::Acquisition::Secondary);
    REQUIRE(secondary.forward(QStringLiteral("tide://feed/7")));
    REQUIRE(waitFor([&router] { return router.requests.size() == 1; }));
    CHECK(router.requests.at(0).kind == NavigationKind::Feed);
    CHECK(router.requests.at(0).feedId == 7);
}

TEST_CASE("test_navigation_argument_parsing_matches_06_section_7", "[single_instance]") {
    SECTION("article and feed ids are positive integers") {
        const auto article =
            tide::services::parseNavigationArgument(QStringLiteral("tide://article/42"));
        REQUIRE(article.has_value());
        CHECK(article->kind == NavigationKind::Article);
        CHECK(article->articleId == 42);

        const auto feed = tide::services::parseNavigationArgument(QStringLiteral("tide://feed/7"));
        REQUIRE(feed.has_value());
        CHECK(feed->kind == NavigationKind::Feed);
        CHECK(feed->feedId == 7);

        CHECK_FALSE(tide::services::parseNavigationArgument(QStringLiteral("tide://article/0"))
                        .has_value());
        CHECK_FALSE(tide::services::parseNavigationArgument(QStringLiteral("tide://article/two"))
                        .has_value());
        CHECK_FALSE(tide::services::parseNavigationArgument(
                        QStringLiteral("tide://article/42/extra"))
                        .has_value());
    }

    SECTION("subscribe carries a decoded http(s) URL") {
        const auto subscribe = tide::services::parseNavigationArgument(
            QStringLiteral("tide://subscribe?url=https%3A%2F%2Fexample.com%2Ffeed%3Fa%3D1"));
        REQUIRE(subscribe.has_value());
        CHECK(subscribe->kind == NavigationKind::Subscribe);
        CHECK(subscribe->subscribeUrl == QUrl(QStringLiteral("https://example.com/feed?a=1")));

        // 06 §7 — anything that is not a web feed is refused before a dialog sees it.
        CHECK_FALSE(tide::services::parseNavigationArgument(
                        QStringLiteral("tide://subscribe?url=javascript%3Aalert(1)"))
                        .has_value());
        CHECK_FALSE(tide::services::parseNavigationArgument(
                        QStringLiteral("tide://subscribe?url=file%3A%2F%2F%2Fetc%2Fpasswd"))
                        .has_value());
        CHECK_FALSE(tide::services::parseNavigationArgument(QStringLiteral("tide://subscribe"))
                        .has_value());
    }

    SECTION("an .opml import is always a local file") {
        QTemporaryDir dir;
        REQUIRE(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("feeds.opml"));
        QFile opml(path);
        REQUIRE(opml.open(QIODevice::WriteOnly));
        opml.write("<opml version=\"2.0\"/>");
        opml.close();

        // A scheme-less path, relative or absolute, and a file: URL are the three local forms.
        const auto absolute = tide::services::parseNavigationArgument(path);
        REQUIRE(absolute.has_value());
        CHECK(absolute->kind == NavigationKind::ImportOpml);
        CHECK(absolute->opmlPath == path);

        const auto relative =
            tide::services::parseNavigationArgument(QStringLiteral("feeds.opml"));
        REQUIRE(relative.has_value());
        CHECK(relative->kind == NavigationKind::ImportOpml);
        CHECK(relative->opmlPath == QStringLiteral("feeds.opml"));

        const auto fileUrl =
            tide::services::parseNavigationArgument(QStringLiteral("file:///tmp/feeds.opml"));
        REQUIRE(fileUrl.has_value());
        CHECK(fileUrl->kind == NavigationKind::ImportOpml);
        CHECK(fileUrl->opmlPath == QStringLiteral("/tmp/feeds.opml"));

        // 06 §7 — a remote or script URL is not a local file to import, whatever it ends with.
        CHECK_FALSE(tide::services::parseNavigationArgument(
                        QStringLiteral("https://evil.com/feeds.opml"))
                        .has_value());
        CHECK_FALSE(tide::services::parseNavigationArgument(
                        QStringLiteral("javascript:alert(1)//.opml"))
                        .has_value());
        CHECK_FALSE(tide::services::parseNavigationArgument(QStringLiteral("file://")).has_value());
    }

    SECTION("activations and unrecognised arguments") {
        const auto activate = tide::services::parseNavigationArgument(QStringLiteral("ACTIVATE"));
        REQUIRE(activate.has_value());
        CHECK(activate->kind == NavigationKind::Activate);

        const auto empty = tide::services::parseNavigationArgument(QString());
        REQUIRE(empty.has_value());
        CHECK(empty->kind == NavigationKind::Activate);

        CHECK_FALSE(
            tide::services::parseNavigationArgument(QStringLiteral("https://example.com/feed"))
                .has_value());
        CHECK_FALSE(tide::services::parseNavigationArgument(
                        QStringLiteral("tide://unknown/1"))
                        .has_value());
    }
}

TEST_CASE("test_startup_acquires_the_lock_before_opening_the_database", "[single_instance]") {
    // T1.7 correction 2 / 01 §7: the ordering is a contract, so it is asserted rather than left
    // to review. main.cpp is the only place the startup sequence exists.
    const QString source = readSourceFile(QStringLiteral("src/app/main.cpp"));
    REQUIRE_FALSE(source.isEmpty());

    const qsizetype acquired = source.indexOf(QStringLiteral("guard.acquire()"));
    const qsizetype forwarded = source.indexOf(QStringLiteral("guard.forward("));
    const qsizetype database = source.indexOf(QStringLiteral("runSmoke(dataDir)"));
    const qsizetype released = source.indexOf(QStringLiteral("guard.release()"));

    INFO("acquire at " << acquired << ", forward at " << forwarded << ", open at " << database
                       << ", release at " << released);
    REQUIRE(acquired > 0);
    REQUIRE(forwarded > acquired);
    REQUIRE(database > forwarded);  // the smoke probe opens the database; it runs last
    REQUIRE(released > database);   // and the lock is gone before the process exits
}
