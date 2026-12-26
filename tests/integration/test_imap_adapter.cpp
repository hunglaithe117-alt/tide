// A newsletter mailbox polled through the scheduler, the IMAP adapter and ingest (T7.4b b, c, e),
// against the local IMAPS fixture and an in-memory Keychain.
#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QFile>
#include <QHash>
#include <QSignalSpy>
#include <QTemporaryDir>

#include "core/log.h"
#include "integration/area_helpers.h"
#include "net/http_fetcher.h"
#include "services/fetch_scheduler.h"
#include "services/ingest_pipeline.h"
#include "services/sources/source_adapters.h"
#include "services/sources/source_registry.h"
#include "support/local_imap_fixture.h"

namespace tide {
namespace {

using test::column;
using test::finished;
using test::scalar;

const QByteArray kPassword = "Zq7-newsletter-pass-91";

class Keychain final : public platform::IKeychainBridge {
public:
    bool setSecret(const QString& key, const QString& secret, QString*) override {
        secrets.insert(key, secret);
        return true;
    }
    std::optional<QString> getSecret(const QString& key, QString*) const override {
        if (!secrets.contains(key)) return std::nullopt;
        return secrets.value(key);
    }
    bool deleteSecret(const QString& key, QString*) override {
        secrets.remove(key);
        return true;
    }

    QHash<QString, QString> secrets;
};

test::LocalImapFixture::Message newsletter(quint32 uid) {
    const QByteArray n = QByteArray::number(uid);
    return {uid, "From: Weekly <news@example.com>\r\nSubject: Issue " + n +
                     "\r\nMessage-ID: <issue-" + n +
                     "@example.com>\r\nDate: Sun, 20 Dec 2026 09:00:00 +0000\r\n"
                     "Content-Type: text/html; charset=utf-8\r\n\r\n"
                     "<p onclick=\"x()\">Hello " + n + "</p><script>bad()</script>\r\n"};
}

QByteArray contentsOf(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

}  // namespace

TEST_CASE("a mailbox poll stores sanitized posts once and keeps the password out",
          "[imap_adapter]") {
    QTemporaryDir logs;
    core::LogConfig config;
    config.filePath = logs.filePath(QStringLiteral("tide.log"));
    config.level = core::LogLevel::Trace;
    REQUIRE(core::Logger::init(config));

    test::LocalImapFixture server;
    server.password = kPassword;
    server.messages = {newsletter(1), newsletter(2), newsletter(3)};
    test::StorageFixture storage;
    net::HttpFetcher fetcher;
    Keychain keychain;
    services::SourceOptions sourceOptions;
    sourceOptions.imap.policy.allowLoopback = true;
    sourceOptions.imap.inactivityTimeoutMs = 5'000 * test::kTimeScale;
    sourceOptions.imap.hardTimeoutMs = 10'000 * test::kTimeScale;
    sourceOptions.imap.caCertificatesForTests = server.caCertificates();
    services::SourceRegistry sources(fetcher, &keychain, sourceOptions);

    // Connect the mailbox as the add dialog does.
    services::ISourceAdapter* adapter = sources.adapterForKind(SourceKind::Imap);
    const auto resolved = finished(adapter->resolve(
        {{QStringLiteral("host"), QStringLiteral("127.0.0.1")},
         {QStringLiteral("port"), QString::number(server.port())},
         {QStringLiteral("username"), QStringLiteral("alice")},
         {QStringLiteral("password"), QString::fromLatin1(kPassword)}}));
    INFO(resolved.error.toStdString());
    REQUIRE(resolved.ok());
    Feed feed;
    feed.url = resolved.subscription.url;
    feed.urlKey = resolved.subscription.urlKey;
    feed.title = resolved.subscription.title;
    feed.sourceKind = resolved.subscription.kind;
    feed.sourceConfigJson = resolved.subscription.configJson;
    const qint64 id = storage.addFeed(feed);
    QString error;
    REQUIRE(sources.storeSecret(SourceKind::Imap, id, resolved.subscription.secret, &error));

    services::IngestPipeline pipeline(storage.engine(), nullptr);
    services::SchedulerOptions options;
    options.transport = sources.transport();
    services::FetchScheduler scheduler(storage.engine(), fetcher, storage.settings(), pipeline,
                                       nullptr, std::move(options));
    QSignalSpy done(&scheduler, &services::FetchScheduler::feedFinished);
    const auto poll = [&] {
        const qsizetype before = done.size();
        scheduler.refresh({id});
        REQUIRE(test::waitFor([&] { return done.size() > before; }, 15'000 * test::kTimeScale));
        INFO(storage.feed(id).lastError.toStdString());
        REQUIRE(storage.feed(id).lastError.isEmpty());
    };

    poll();
    const QStringList guids =
        column(storage, QStringLiteral("SELECT guid FROM article ORDER BY guid"));
    REQUIRE(guids.size() == 3);
    CHECK(guids[0] == QStringLiteral("imap:msgid:issue-1@example.com"));
    for (const QString& html :
         column(storage, QStringLiteral("SELECT content_html FROM article"))) {
        CHECK(html.contains(QStringLiteral("Hello")));
        CHECK_FALSE(html.contains(QStringLiteral("onclick")));
        CHECK_FALSE(html.contains(QStringLiteral("bad()")));
    }
    CHECK(storage.feed(id).sourceConfigJson.contains(QStringLiteral("\"lastUid\":3")));

    // Nothing new: the cursor came back from the database.
    const qsizetype commandsBefore = server.commands().size();
    poll();
    CHECK(scalar(storage, QStringLiteral("SELECT COUNT(*) FROM article")) == QStringLiteral("3"));
    CHECK(scalar(storage, QStringLiteral("SELECT item_count FROM fetch_log ORDER BY id DESC "
                                         "LIMIT 1"))
          == QStringLiteral("0"));
    bool askedFromFour = false;
    for (const QByteArray& command : server.commands().mid(commandsBefore)) {
        CHECK_FALSE(command.contains("UID FETCH"));
        askedFromFour = askedFromFour || command.contains("UID 4:*");
    }
    CHECK(askedFromFour);

    // Neither the database files nor the log hold the password.
    test::execute(storage, QStringLiteral("PRAGMA wal_checkpoint(FULL)"));
    core::Logger::shutdown();
    const QDir data(QFileInfo(storage.filePath(QStringLiteral("tide.db"))).absolutePath());
    const QStringList files = data.entryList({QStringLiteral("tide.db*")}, QDir::Files);
    REQUIRE_FALSE(files.isEmpty());
    for (const QString& name : files) {
        INFO(name.toStdString());
        CHECK_FALSE(contentsOf(data.filePath(name)).contains(kPassword));
    }
    const QByteArray log = contentsOf(config.filePath);
    CHECK_FALSE(log.isEmpty());  // Otherwise the next line would prove nothing.
    CHECK_FALSE(log.contains(kPassword));
}

}  // namespace tide
