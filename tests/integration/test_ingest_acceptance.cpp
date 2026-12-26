// T4.5a: a hostile item beside good ones, the headless OPML import, and where ingest does its work.
#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <memory>

#include "services/ingest_pipeline.h"
#include "storage/repositories/statement.h"
#include "storage/storage_signals.h"
#include "support/local_http_fixture.h"
#include "support/storage_fixture.h"

using namespace tide;

namespace {

constexpr qint64 kNow = 1'800'000'000;

services::IngestJob jobFor(const Feed& feed, const QByteArray& items) {
    services::IngestJob job;
    job.feed = feed;
    job.response.status = net::FetchStatus::Ok;
    job.response.httpStatus = 200;
    job.response.contentType = QStringLiteral("application/rss+xml");
    job.response.finalUrl = QUrl(feed.url);
    job.response.body = std::make_shared<const QByteArray>(
        "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>Mixed</title>" + items
        + "</channel></rss>");
    job.startedAt = kNow - 1;
    job.finishedAt = kNow;
    return job;
}

QStringList column(test::StorageFixture& storage, const char* sql) {
    return storage.run([sql](storage::StorageContext& context) {
        storage::Statement statement(context.db, sql, "read");
        QStringList values;
        bool row = false;
        for (;;) {
            test::StorageFixture::check(statement.step(&row));
            if (!row) return values;
            values << statement.text(0);
        }
    });
}

bool ingest(services::IngestPipeline& pipeline, services::IngestJob job) {
    const auto outcome = pipeline.ingest(std::move(job));
    return test::waitFor([&] { return outcome.isFinished(); }) && outcome.result().ok;
}

QByteArray good(const char* id) {
    return "<item><guid>" + QByteArray(id) + "</guid><title>" + id
           + "</title><description>body</description></item>";
}

qint64 addFeed(test::StorageFixture& storage) {
    Feed feed;
    feed.url = QStringLiteral("https://mixed.example/feed");
    return storage.addFeed(feed);
}

}  // namespace

TEST_CASE("three good items and a hostile one give three rows and one insert signal",
          "[ingest_acceptance]") {
    test::StorageFixture storage;
    services::IngestPipeline pipeline(storage.engine(), nullptr);
    const qint64 id = addFeed(storage);
    QSignalSpy inserted(storage.engine().storageSignals(),
                        &storage::StorageSignals::articlesInserted);
    // Nothing in the hostile item may be kept: script elements, script addresses and an entity
    // that was never declared.
    const QByteArray hostile =
        "<item><script>alert(1)</script><link>javascript:alert(2)</link>"
        "<enclosure url=\"javascript:alert(3)\" type=\"audio/mpeg\" length=\"-1\"/>"
        "<pubDate>&bomb;</pubDate></item>";

    REQUIRE(ingest(pipeline, jobFor(storage.feed(id),
                                    good("one") + hostile + good("two") + good("three"))));
    REQUIRE(test::waitFor([&] { return inserted.count() >= 1; }));

    CHECK(column(storage, "SELECT title FROM article ORDER BY title")
          == QStringList{QStringLiteral("one"), QStringLiteral("three"), QStringLiteral("two")});
    CHECK(inserted.count() == 1);
    CHECK(inserted.first().first().value<QVector<qint64>>().size() == 3);
}

TEST_CASE("ingest asked for on the main thread sanitizes on another", "[ingest_acceptance]") {
#ifdef QT_NO_DEBUG
    SKIP("the thread is checked by an assertion, which this build leaves out");
#else
    // The pipeline asserts that preparing, sanitizing included, is not on the main thread, so
    // doing it here would stop the test process.
    test::StorageFixture storage;
    services::IngestPipeline pipeline(storage.engine(), nullptr);
    const qint64 id = addFeed(storage);
    REQUIRE(ingest(pipeline,
                   jobFor(storage.feed(id),
                          "<item><guid>a</guid><title>a</title><description>"
                          "&lt;p onclick='x()'&gt;text&lt;/p&gt;</description></item>")));
    CHECK(column(storage, "SELECT content_html FROM article")
              .join(QString())
              .contains(QStringLiteral("onclick"))
          == false);
#endif
}

TEST_CASE("--import-opml --smoke-import prints the counts as JSON and exits 0",
          "[ingest_acceptance]") {
    const QString app = QStringLiteral(TIDE_APP_PATH);
    REQUIRE(QFileInfo::exists(app));
    QTemporaryDir sandbox;
    REQUIRE(sandbox.isValid());

    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("HOME"), sandbox.filePath(QStringLiteral("home")));
    environment.insert(QStringLiteral("TIDE_DATA_DIR"), sandbox.filePath(QStringLiteral("data")));
    environment.insert(QStringLiteral("TIDE_LOG_DIR"), sandbox.filePath(QStringLiteral("logs")));
    for (const char* variable : {"QT_PLUGIN_PATH", "DYLD_LIBRARY_PATH", "DYLD_FRAMEWORK_PATH"}) {
        environment.remove(QString::fromLatin1(variable));
    }

    const auto run = [&] {
        QProcess process;
        process.setProcessEnvironment(environment);
        process.start(app, {QStringLiteral("--import-opml"),
                            QStringLiteral(TIDE_SOURCE_DIR "/tests/corpus/opml/feeder_export.opml"),
                            QStringLiteral("--smoke-import")});
        if (!process.waitForFinished(60'000)) {
            process.kill();
            process.waitForFinished(5'000);
            return QJsonObject();
        }
        INFO(process.readAllStandardError().toStdString());
        CHECK(process.exitStatus() == QProcess::NormalExit);
        CHECK(process.exitCode() == 0);
        const QByteArray out = process.readAllStandardOutput().trimmed();
        CHECK_FALSE(out.contains('\n'));
        return QJsonDocument::fromJson(out).object();
    };
    const auto counts = [](int imported, int skipped) {
        return QJsonObject{{QStringLiteral("imported"), imported},
                           {QStringLiteral("skipped"), skipped},
                           {QStringLiteral("failed"), 0}};
    };

    CHECK(run() == counts(4, 0));
    CHECK(run() == counts(0, 4));
}
