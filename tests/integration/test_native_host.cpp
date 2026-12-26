// Chrome Native Messaging host framing, handler validation, folder/dedupe behavior,
// SingleInstanceGuard RPC forwarding, and headless `Tide --native-host` end-to-end test.
#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTest>

#include <cstdio>
#include <cstring>

#include "services/library.h"
#include "services/native_host.h"
#include "services/single_instance.h"
#include "storage/migration_runner.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

QJsonObject waitJson(QFuture<QJsonObject> future) {
    QEventLoop loop;
    QFutureWatcher<QJsonObject> watcher;
    QJsonObject result;
    QObject::connect(&watcher, &QFutureWatcher<QJsonObject>::finished, &loop, [&] {
        result = watcher.result();
        loop.quit();
    });
    watcher.setFuture(future);
    loop.exec();
    return result;
}

struct TestEngine {
    QTemporaryDir dir;
    std::unique_ptr<storage::StorageEngine> engine;

    TestEngine() {
        REQUIRE(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("tide.db"));
        storage::StorageError err;
        auto db = storage::openMigrated(dbPath, &err);
        REQUIRE(db);
        REQUIRE_FALSE(db->close().has_value());
        engine = std::make_unique<storage::StorageEngine>(dbPath);
        REQUIRE_FALSE(engine->start().has_value());
    }

    ~TestEngine() {
        if (engine) engine->close();
    }
};

}  // namespace

TEST_CASE("native host framing round-trips and rejects malformed frames", "[native_host]") {
    QString err;
    const QJsonObject msg{
        {QStringLiteral("action"), QStringLiteral("add_feed")},
        {QStringLiteral("url"), QStringLiteral("https://example.com/rss.xml")},
        {QStringLiteral("title"), QStringLiteral("Tin tức Tiếng Việt")},
    };
    const QByteArray frame = encodeNativeMessage(msg, &err);
    REQUIRE(err.isEmpty());
    REQUIRE(frame.size() > 4);

    QJsonObject decoded;
    REQUIRE(decodeNativeMessage(frame, &decoded, &err));
    CHECK(decoded == msg);

    // Too short
    CHECK_FALSE(decodeNativeMessage(QByteArray("\x01\x00", 2), &decoded, &err));

    // Length mismatch
    QByteArray truncated = frame.left(frame.size() - 1);
    CHECK_FALSE(decodeNativeMessage(truncated, &decoded, &err));

    // Oversized header (> 1 MB)
    QByteArray huge(4, '\0');
    const quint32 tooBig = kMaxNativeMessageBytes + 1;
    huge[0] = static_cast<char>(tooBig & 0xFF);
    huge[1] = static_cast<char>((tooBig >> 8) & 0xFF);
    huge[2] = static_cast<char>((tooBig >> 16) & 0xFF);
    huge[3] = static_cast<char>((tooBig >> 24) & 0xFF);
    CHECK_FALSE(decodeNativeMessage(huge, &decoded, &err));

    // Non-object JSON
    QByteArray arrayJson = "[1,2,3]";
    QByteArray arrayFrame(4 + arrayJson.size(), '\0');
    arrayFrame[0] = static_cast<char>(arrayJson.size());
    std::memcpy(arrayFrame.data() + 4, arrayJson.constData(), static_cast<size_t>(arrayJson.size()));
    CHECK_FALSE(decodeNativeMessage(arrayFrame, &decoded, &err));
}

TEST_CASE("native host handler manages feeds, folders, dedupe, and rejects unsafe URLs",
          "[native_host]") {
    TestEngine t;
    qint64 folderId = 0;
    {
        auto f = t.engine->submit(storage::StoragePriority::Interactive,
                                  [&folderId](storage::StorageContext& ctx) {
                                      Folder folder;
                                      folder.name = QStringLiteral("Tech");
                                      return storage::FolderRepository(ctx.db)
                                          .insert(folder, &folderId)
                                          .has_value();
                                  });
        f.waitForFinished();
        REQUIRE_FALSE(f.result());
        REQUIRE(folderId > 0);
    }

    NativeHostHandler handler(*t.engine, nullptr, QStringLiteral("direct"));

    const QJsonObject ping = waitJson(handler.handleRequest(
        QJsonObject{{QStringLiteral("action"), QStringLiteral("ping")}}));
    CHECK(ping.value(QStringLiteral("ok")).toBool());
    CHECK(ping.value(QStringLiteral("mode")).toString() == QLatin1String("direct"));
    CHECK(ping.value(QStringLiteral("feedCount")).toInt() == 0);

    // Reject unsafe or invalid schemes
    for (const char* bad : {"javascript:alert(1)", "file:///etc/passwd", "ftp://example.com/a",
                            "not-a-url", ""}) {
        const QJsonObject res = waitJson(handler.handleRequest(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("add_feed")},
            {QStringLiteral("url"), QLatin1String(bad)},
        }));
        CHECK_FALSE(res.value(QStringLiteral("ok")).toBool());
        CHECK(res.value(QStringLiteral("code")).toString() == QLatin1String("invalid_url"));
    }

    // Reject invalid folderId types/values
    for (const QJsonValue& badVal : {QJsonValue(-1), QJsonValue(0), QJsonValue(1.5),
                                     QJsonValue(QStringLiteral("abc")), QJsonValue(true)}) {
        const QJsonObject bad = waitJson(handler.handleRequest(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("add_feed")},
            {QStringLiteral("url"), QStringLiteral("https://example.com/feed.xml")},
            {QStringLiteral("folderId"), badVal},
        }));
        CHECK_FALSE(bad.value(QStringLiteral("ok")).toBool());
        CHECK(bad.value(QStringLiteral("code")).toString() == QLatin1String("invalid_folder"));
    }

    // Reject non-existent folder
    const QJsonObject badFolder = waitJson(handler.handleRequest(QJsonObject{
        {QStringLiteral("action"), QStringLiteral("add_feed")},
        {QStringLiteral("url"), QStringLiteral("https://example.com/feed.xml")},
        {QStringLiteral("folderId"), 99999},
    }));
    CHECK_FALSE(badFolder.value(QStringLiteral("ok")).toBool());
    CHECK(badFolder.value(QStringLiteral("code")).toString() == QLatin1String("invalid_folder"));

    // Add valid feed into Tech folder (fragment must be stripped from stored URL)
    const QJsonObject added = waitJson(handler.handleRequest(QJsonObject{
        {QStringLiteral("action"), QStringLiteral("add_feed")},
        {QStringLiteral("url"), QStringLiteral("https://EXAMPLE.com/feed.xml#frag")},
        {QStringLiteral("title"), QStringLiteral("Example News")},
        {QStringLiteral("folderId"), folderId},
    }));
    REQUIRE(added.value(QStringLiteral("ok")).toBool());
    CHECK_FALSE(added.value(QStringLiteral("existed")).toBool());
    const qint64 feedId = added.value(QStringLiteral("feedId")).toInteger();
    CHECK(feedId > 0);
    CHECK(added.value(QStringLiteral("folderId")).toInteger() == folderId);
    CHECK_FALSE(added.value(QStringLiteral("url")).toString().contains(QLatin1Char('#')));
    CHECK(added.value(QStringLiteral("canonicalKey")).toString()
          == QLatin1String("https://example.com/feed.xml"));

    // Second feed with empty title defaults title to URL and places at position 1
    const QJsonObject second = waitJson(handler.handleRequest(QJsonObject{
        {QStringLiteral("action"), QStringLiteral("add_feed")},
        {QStringLiteral("url"), QStringLiteral("https://example.com/second.xml")},
        {QStringLiteral("title"), QStringLiteral("")},
        {QStringLiteral("folderId"), folderId},
    }));
    REQUIRE(second.value(QStringLiteral("ok")).toBool());
    CHECK(second.value(QStringLiteral("title")).toString()
          == QLatin1String("https://example.com/second.xml"));
    const qint64 secondId = second.value(QStringLiteral("feedId")).toInteger();
    {
        auto f = t.engine->submit(storage::StoragePriority::Interactive,
                                  [feedId, secondId](storage::StorageContext& ctx) {
                                      storage::FeedRepository repo(ctx.db);
                                      Feed a, b;
                                      bool fa = false, fb = false;
                                      REQUIRE_FALSE(repo.get(feedId, &a, &fa).has_value());
                                      REQUIRE_FALSE(repo.get(secondId, &b, &fb).has_value());
                                      REQUIRE(fa);
                                      REQUIRE(fb);
                                      CHECK_FALSE(a.url.contains(QLatin1Char('#')));
                                      CHECK(a.position == 0);
                                      CHECK(b.position == 1);
                                      return true;
                                  });
        f.waitForFinished();
        CHECK(f.result());
    }

    // Duplicate detection via canonicalUrlKey
    const QJsonObject dup = waitJson(handler.handleRequest(QJsonObject{
        {QStringLiteral("action"), QStringLiteral("add_feed")},
        {QStringLiteral("url"), QStringLiteral("https://example.com/feed.xml?utm_source=chrome")},
    }));
    REQUIRE(dup.value(QStringLiteral("ok")).toBool());
    CHECK(dup.value(QStringLiteral("existed")).toBool());
    CHECK(dup.value(QStringLiteral("feedId")).toInteger() == feedId);
    CHECK(dup.value(QStringLiteral("title")).toString() == QLatin1String("Example News"));
    CHECK(dup.value(QStringLiteral("folderId")).toInteger() == folderId);

    // check_urls reports subscribed vs not subscribed
    const QJsonObject checked = waitJson(handler.handleRequest(QJsonObject{
        {QStringLiteral("action"), QStringLiteral("check_urls")},
        {QStringLiteral("urls"),
         QJsonArray{QStringLiteral("https://example.com/feed.xml"),
                    QStringLiteral("https://other.example/rss.xml")}},
    }));
    REQUIRE(checked.value(QStringLiteral("ok")).toBool());
    const QJsonArray results = checked.value(QStringLiteral("results")).toArray();
    REQUIRE(results.size() == 2);
    CHECK(results[0].toObject().value(QStringLiteral("subscribed")).toBool());
    CHECK_FALSE(results[1].toObject().value(QStringLiteral("subscribed")).toBool());

    // list_feeds returns both feeds ordered cleanly without loading blobs
    const QJsonObject listed = waitJson(handler.handleRequest(
        QJsonObject{{QStringLiteral("action"), QStringLiteral("list_feeds")}}));
    REQUIRE(listed.value(QStringLiteral("ok")).toBool());
    CHECK(listed.value(QStringLiteral("feeds")).toArray().size() == 2);

    // status includes folder list and updated count
    const QJsonObject status = waitJson(handler.handleRequest(
        QJsonObject{{QStringLiteral("action"), QStringLiteral("status")}}));
    CHECK(status.value(QStringLiteral("ok")).toBool());
    CHECK(status.value(QStringLiteral("feedCount")).toInt() == 2);
    CHECK(status.value(QStringLiteral("folders")).toArray().size() == 1);
}

TEST_CASE("native host app mode uses Library and returns stored metadata for duplicates",
          "[native_host]") {
    TestEngine t;
    qint64 folderA = 0;
    qint64 folderB = 0;
    {
        auto f = t.engine->submit(storage::StoragePriority::Interactive,
                                  [&folderA, &folderB](storage::StorageContext& ctx) {
                                      Folder a, b;
                                      a.name = QStringLiteral("Folder A");
                                      b.name = QStringLiteral("Folder B");
                                      auto repo = storage::FolderRepository(ctx.db);
                                      return !repo.insert(a, &folderA).has_value()
                                          && !repo.insert(b, &folderB).has_value();
                                  });
        f.waitForFinished();
        REQUIRE(f.result());
    }

    Library library(*t.engine, nullptr);
    QObject owner;
    NativeHostHandler handler(*t.engine, &library, QStringLiteral("app"), {}, &owner);

    const QJsonObject added = waitJson(handler.handleRequest(QJsonObject{
        {QStringLiteral("action"), QStringLiteral("add_feed")},
        {QStringLiteral("url"), QStringLiteral("https://blog.example.com/rss.xml#top")},
        {QStringLiteral("title"), QStringLiteral("Stored Title")},
        {QStringLiteral("folderId"), folderA},
    }));
    REQUIRE(added.value(QStringLiteral("ok")).toBool());
    CHECK_FALSE(added.value(QStringLiteral("existed")).toBool());
    CHECK(added.value(QStringLiteral("mode")).toString() == QLatin1String("app"));
    CHECK(added.value(QStringLiteral("title")).toString() == QLatin1String("Stored Title"));
    CHECK(added.value(QStringLiteral("folderId")).toInteger() == folderA);
    CHECK_FALSE(added.value(QStringLiteral("url")).toString().contains(QLatin1Char('#')));
    const qint64 feedId = added.value(QStringLiteral("feedId")).toInteger();

    // Re-adding with different title, tracking query param, and Folder B must return stored data.
    const QJsonObject dup = waitJson(handler.handleRequest(QJsonObject{
        {QStringLiteral("action"), QStringLiteral("add_feed")},
        {QStringLiteral("url"), QStringLiteral("https://blog.example.com/rss.xml?utm_source=ext")},
        {QStringLiteral("title"), QStringLiteral("Caller Override")},
        {QStringLiteral("folderId"), folderB},
    }));
    REQUIRE(dup.value(QStringLiteral("ok")).toBool());
    CHECK(dup.value(QStringLiteral("existed")).toBool());
    CHECK(dup.value(QStringLiteral("feedId")).toInteger() == feedId);
    CHECK(dup.value(QStringLiteral("title")).toString() == QLatin1String("Stored Title"));
    CHECK(dup.value(QStringLiteral("folderId")).toInteger() == folderA);
    CHECK(dup.value(QStringLiteral("url")).toString()
          == QLatin1String("https://blog.example.com/rss.xml"));
    CHECK(dup.value(QStringLiteral("canonicalKey")).toString()
          == QLatin1String("https://blog.example.com/rss.xml"));

    // Invalid folderId is still rejected in app mode.
    const QJsonObject badFolder = waitJson(handler.handleRequest(QJsonObject{
        {QStringLiteral("action"), QStringLiteral("add_feed")},
        {QStringLiteral("url"), QStringLiteral("https://other.example.com/feed.xml")},
        {QStringLiteral("folderId"), 99999},
    }));
    CHECK_FALSE(badFolder.value(QStringLiteral("ok")).toBool());
    CHECK(badFolder.value(QStringLiteral("code")).toString() == QLatin1String("invalid_folder"));
}

TEST_CASE("single-instance guard forwards RPC JSON while preserving launch arguments",
          "[native_host]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    SingleInstanceGuard primary(dir.path());
    REQUIRE(primary.acquire() == SingleInstanceGuard::Acquisition::Primary);

    QString seenAction;
    primary.setRpcHandler([&seenAction](const QJsonObject& req,
                                        SingleInstanceGuard::RpcRespond respond) {
        seenAction = req.value(QStringLiteral("action")).toString();
        respond(QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("echo"), seenAction},
            {QStringLiteral("mode"), QStringLiteral("app")},
        });
    });

    // Legacy launch argument forwarding still works alongside rpcHandler.
    class Recorder final : public NavigationRouter {
    public:
        void navigate(const NavigationRequest& r) override { last = r; }
        std::optional<NavigationRequest> last;
    } recorder;
    primary.setRouter(&recorder);
    SingleInstanceGuard secondary(dir.path());
    REQUIRE(secondary.acquire() == SingleInstanceGuard::Acquisition::Secondary);
    REQUIRE(secondary.forward(QStringLiteral("tide://subscribe?url=https%3A%2F%2Fexample.com%2Ff")));
    REQUIRE(QTest::qWaitFor([&] { return recorder.last.has_value(); }, 2000));
    CHECK(recorder.last->kind == NavigationKind::Subscribe);

    // End-to-end: child `Tide --native-host` detects Secondary and forwards via RPC:.
    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("TIDE_DATA_DIR"), dir.path());
    env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    proc.setProcessEnvironment(env);
    proc.start(QString::fromUtf8(TIDE_APP_PATH), {QStringLiteral("--native-host")});
    REQUIRE(proc.waitForStarted(5000));

    QString err;
    proc.write(encodeNativeMessage(
        QJsonObject{{QStringLiteral("action"), QStringLiteral("status")}}, &err));
    proc.closeWriteChannel();
    REQUIRE(QTest::qWaitFor([&] { return proc.state() == QProcess::NotRunning; }, 10000));
    const QByteArray rawErr = proc.readAllStandardError();
    INFO(rawErr.toStdString());
    CHECK(rawErr.isEmpty());
    CHECK(proc.exitCode() == 0);
    CHECK(seenAction == QLatin1String("status"));

    const QByteArray rawOut = proc.readAllStandardOutput();
    QJsonObject reply;
    REQUIRE(decodeNativeMessage(rawOut, &reply, &err));
    CHECK(reply.value(QStringLiteral("ok")).toBool());
    CHECK(reply.value(QStringLiteral("mode")).toString() == QLatin1String("app"));
    CHECK(reply.value(QStringLiteral("echo")).toString() == QLatin1String("status"));
}

TEST_CASE("Tide --native-host handles framed stdio requests directly when app is closed",
          "[native_host]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("TIDE_DATA_DIR"), dir.path());
    env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    proc.setProcessEnvironment(env);
    proc.start(QString::fromUtf8(TIDE_APP_PATH), {QStringLiteral("--native-host")});
    REQUIRE(proc.waitForStarted(5000));

    QString err;
    const QByteArray req1 =
        encodeNativeMessage(QJsonObject{{QStringLiteral("action"), QStringLiteral("ping")}}, &err);
    const QByteArray req2 = encodeNativeMessage(
        QJsonObject{
            {QStringLiteral("action"), QStringLiteral("add_feed")},
            {QStringLiteral("url"), QStringLiteral("https://example.org/atom.xml")},
            {QStringLiteral("title"), QStringLiteral("Org Atom")},
        },
        &err);
    proc.write(req1 + req2);
    proc.closeWriteChannel();
    REQUIRE(proc.waitForFinished(10000));
    const QByteArray rawErr = proc.readAllStandardError();
    INFO(rawErr.toStdString());
    CHECK(rawErr.isEmpty());
    CHECK(proc.exitCode() == 0);

    const QByteArray rawOut = proc.readAllStandardOutput();
    qsizetype pos = 0;
    auto nextFrame = [&]() -> QJsonObject {
        REQUIRE(pos + 4 <= rawOut.size());
        const auto* p = reinterpret_cast<const unsigned char*>(rawOut.constData() + pos);
        const quint32 len = static_cast<quint32>(p[0]) | (static_cast<quint32>(p[1]) << 8)
                          | (static_cast<quint32>(p[2]) << 16)
                          | (static_cast<quint32>(p[3]) << 24);
        REQUIRE(pos + 4 + static_cast<qsizetype>(len) <= rawOut.size());
        QJsonObject obj;
        REQUIRE(decodeNativeMessage(rawOut.mid(pos, 4 + static_cast<qsizetype>(len)), &obj, &err));
        pos += 4 + static_cast<qsizetype>(len);
        return obj;
    };

    const QJsonObject r1 = nextFrame();
    CHECK(r1.value(QStringLiteral("ok")).toBool());
    CHECK(r1.value(QStringLiteral("mode")).toString() == QLatin1String("direct"));
    CHECK(r1.value(QStringLiteral("feedCount")).toInt() == 0);

    const QJsonObject r2 = nextFrame();
    CHECK(r2.value(QStringLiteral("ok")).toBool());
    CHECK_FALSE(r2.value(QStringLiteral("existed")).toBool());
    CHECK(r2.value(QStringLiteral("feedId")).toInteger() > 0);
    CHECK(pos == rawOut.size());
}

}  // namespace tide::services
