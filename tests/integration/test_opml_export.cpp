// OPML export, and the round trip back into an empty database.
#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QDir>
#include <QFile>

#if defined(Q_OS_UNIX)
#include <unistd.h>
#endif
#include <QFuture>
#include <QString>

#include "services/opml_service.h"
#include "storage/repositories/folder_repository.h"
#include "support/corpus.h"
#include "support/opml_tree.h"
#include "support/storage_fixture.h"

using tide::services::ExportReport;
using tide::services::ImportReport;
using tide::services::OpmlService;
using tide::test::readCorpus;
using tide::test::StorageFixture;
using tide::test::Subscriptions;
using tide::test::subscriptions;

namespace {

constexpr qint64 kNow = 1800000000;

QByteArray readAll(const QString& path) {
    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly));
    return file.readAll();
}

ExportReport exportTo(OpmlService& service, const QString& path) {
    QFuture<ExportReport> future = service.exportFile(path, kNow);
    future.waitForFinished();
    REQUIRE_FALSE(future.isCanceled());
    return future.result();
}

void importInto(OpmlService& service, const QByteArray& bytes) {
    QFuture<ImportReport> future = service.import(bytes, kNow);
    future.waitForFinished();
    REQUIRE(future.result().ok());
}

}  // namespace

TEST_CASE("test_opml_export_round_trips_through_an_empty_database", "[opml_export]") {
    StorageFixture source;
    OpmlService sourceService(source.engine());
    importInto(sourceService, readCorpus("opml/feeder_export.opml"));
    const QString path = source.filePath(QStringLiteral("out.opml"));
    const ExportReport report = exportTo(sourceService, path);
    REQUIRE(report.ok());
    CHECK(report.feedCount == 4);
    CHECK(report.folderCount == 4);

    StorageFixture target;
    OpmlService targetService(target.engine());
    importInto(targetService, readAll(path));
    const Subscriptions before = subscriptions(source);
    const Subscriptions after = subscriptions(target);
    CHECK(after.folders == before.folders);
    CHECK(after.folderOf == before.folderOf);

    const QString again = target.filePath(QStringLiteral("again.opml"));
    REQUIRE(exportTo(targetService, again).ok());
    CHECK(readAll(again) == readAll(path));
}

TEST_CASE("test_opml_export_handles_a_folder_moved_under_a_newer_one", "[opml_export]") {
    StorageFixture fixture;
    fixture.run([](tide::storage::StorageContext& context) {
        tide::storage::FolderRepository folders(context.db);
        tide::Folder older;
        older.name = QStringLiteral("Older");
        tide::Folder newer;
        newer.name = QStringLiteral("Newer");
        qint64 olderId = 0;
        qint64 newerId = 0;
        StorageFixture::check(folders.insert(older, &olderId));
        StorageFixture::check(folders.insert(newer, &newerId));
        StorageFixture::check(folders.move(olderId, newerId, 0));
        return 0;
    });
    OpmlService service(fixture.engine());
    const QString path = fixture.filePath(QStringLiteral("out.opml"));
    REQUIRE(exportTo(service, path).ok());

    StorageFixture target;
    OpmlService targetService(target.engine());
    importInto(targetService, readAll(path));
    CHECK(subscriptions(target).folders ==
          QStringList{QStringLiteral("Newer"), QStringLiteral("Newer/Older")});
}

TEST_CASE("test_opml_export_keeps_the_previous_file_when_it_fails", "[opml_export]") {
    StorageFixture fixture;
    OpmlService service(fixture.engine());
    const QString folder = fixture.filePath(QStringLiteral("locked"));
    REQUIRE(QDir().mkpath(folder));
    const QString path = folder + QStringLiteral("/subs.opml");
    {
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly));
        file.write("previous");
    }
    // A read-only file makes QSaveFile refuse, as a full disk or a crash would leave it.
    // Root bypasses POSIX read-only permissions inside container environments.
#if defined(Q_OS_UNIX)
    const bool isRoot = ::geteuid() == 0;
#else
    const bool isRoot = false;
#endif
    if (!isRoot) {
        REQUIRE(QFile::setPermissions(path, QFileDevice::ReadOwner));
        const ExportReport report = exportTo(service, path);
        CHECK_FALSE(report.ok());
        CHECK(report.feedCount == 0);
        CHECK(readAll(path) == "previous");
        CHECK(QDir(folder).entryList(QDir::Files).size() == 1);
    }

    CHECK_FALSE(exportTo(service, fixture.filePath(QStringLiteral("no/such/dir.opml"))).ok());
}
