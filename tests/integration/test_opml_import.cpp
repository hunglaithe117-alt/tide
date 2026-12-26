// OPML import into a real database.
#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QCoreApplication>
#include <QFuture>
#include <QSignalSpy>
#include <QString>
#include <QStringList>

#include <optional>

#include "core/types.h"
#include "services/opml_service.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/statement.h"
#include "support/corpus.h"
#include "support/opml_tree.h"
#include "support/storage_fixture.h"

using tide::Feed;
using tide::Folder;
using tide::services::ImportReport;
using tide::services::OpmlFailure;
using tide::services::OpmlService;
using tide::storage::FolderRepository;
using tide::storage::StorageContext;
using tide::storage::StorageSignals;
using tide::test::readCorpus;
using tide::test::StorageFixture;
using tide::test::Subscriptions;
using tide::test::subscriptions;

namespace {

constexpr qint64 kNow = 1800000000;

ImportReport wait(QFuture<ImportReport> future) {
    future.waitForFinished();
    REQUIRE_FALSE(future.isCanceled());
    return future.result();
}

qint64 addFolder(StorageFixture& fixture, const QString& name) {
    return fixture.run([&](StorageContext& context) {
        Folder folder;
        folder.name = name;
        qint64 id = 0;
        StorageFixture::check(FolderRepository(context.db).insert(folder, &id));
        return id;
    });
}

QByteArray flatOpml(int count) {
    QByteArray body = "<opml version=\"2.0\"><body>";
    for (int index = 0; index < count; ++index) {
        body += "<outline type=\"rss\" text=\"F\" xmlUrl=\"https://many.example/" +
                QByteArray::number(index) + "\"/>";
    }
    return body + "</body></opml>";
}

}  // namespace

TEST_CASE("test_opml_import_builds_the_exact_folder_tree", "[opml_import]") {
    StorageFixture fixture;
    OpmlService service(fixture.engine());
    const ImportReport report = wait(service.import(readCorpus("opml/feeder_export.opml"), kNow));
    REQUIRE(report.ok());
    CHECK(report.importedCount == 4);
    CHECK(report.createdFolderCount == 4);
    CHECK(report.skippedDuplicateCount == 0);
    CHECK(report.failedItems.isEmpty());

    const Subscriptions stored = subscriptions(fixture);
    CHECK(stored.folders == QStringList{QString::fromUtf8("Tin tức"),
                                        QStringLiteral("Empty folder"),
                                        QString::fromUtf8("Tin tức/Công nghệ"),
                                        QString::fromUtf8("Tin tức/Công nghệ/日本語")});
    CHECK(stored.folderOf.value(QStringLiteral("https://root.example/feed")).isEmpty());
    CHECK(stored.folderOf.value(QStringLiteral("https://deep.example/rss")) ==
          QString::fromUtf8("Tin tức/Công nghệ/日本語"));
    const Feed renamed = stored.feeds.value(QStringLiteral("https://tech.example/rss?a=1&b=2"));
    CHECK(renamed.title == QStringLiteral("Publisher & Co"));
    CHECK(renamed.displayTitle() == QStringLiteral("My name for it"));
    CHECK(stored.feeds.value(QStringLiteral("https://root.example/feed")).siteUrl ==
          QStringLiteral("https://root.example/"));
}

TEST_CASE("test_opml_import_twice_changes_nothing", "[opml_import]") {
    StorageFixture fixture;
    OpmlService service(fixture.engine());
    wait(service.import(readCorpus("opml/feeder_export.opml"), kNow));
    const Subscriptions before = subscriptions(fixture);
    const ImportReport report =
        wait(service.import(readCorpus("opml/feeder_export.opml"), kNow + 1));
    CHECK(report.importedCount == 0);
    CHECK(report.createdFolderCount == 0);
    CHECK(report.assignedFolderCount == 0);
    CHECK(report.skippedDuplicateCount == 4);
    CHECK(report.skippedDuplicates.size() == 4);
    const Subscriptions after = subscriptions(fixture);
    CHECK(after.folders == before.folders);
    CHECK(after.folderOf == before.folderOf);
}

TEST_CASE("test_opml_import_merges_duplicates_and_folder_case", "[opml_import]") {
    StorageFixture fixture;
    OpmlService service(fixture.engine());
    const ImportReport report = wait(service.import(readCorpus("opml/duplicates.opml"), kNow));
    CHECK(report.importedCount == 2);
    CHECK(report.skippedDuplicateCount == 1);
    REQUIRE(report.skippedDuplicates.size() == 1);
    CHECK(report.skippedDuplicates.at(0).title == QStringLiteral("One again"));
    const Subscriptions stored = subscriptions(fixture);
    CHECK(stored.folders == QStringList{QStringLiteral("A"), QStringLiteral("B")});
    CHECK(stored.feeds.size() == 2);
}

TEST_CASE("test_opml_import_reports_invalid_items_and_keeps_the_rest", "[opml_import]") {
    StorageFixture fixture;
    OpmlService service(fixture.engine());
    const ImportReport report = wait(service.import(readCorpus("opml/invalid_urls.opml"), kNow));
    REQUIRE(report.ok());
    CHECK(report.importedCount == 2);
    REQUIRE(report.failedItems.size() == 5);
    CHECK(report.failedItems.at(0).reason == QStringLiteral("invalid scheme 'javascript:'"));

    QVector<OpmlFailure> corrected = report.failedItems;
    corrected[1].url = QStringLiteral("https://files.example/feed.xml");
    const ImportReport retried = wait(service.retryFailed(corrected, kNow));
    CHECK(retried.importedCount == 1);
    CHECK(retried.failedItems.size() == 4);
    CHECK(retried.createdFolderCount == 0);
    const Subscriptions stored = subscriptions(fixture);
    CHECK(stored.feeds.size() == 3);
    CHECK(stored.folderOf.value(QStringLiteral("https://files.example/feed.xml")) ==
          QStringLiteral("Mixed"));
    CHECK(stored.feeds.value(QStringLiteral("https://untitled.example/feed")).title ==
          QStringLiteral("https://untitled.example/feed"));
}

TEST_CASE("test_opml_import_files_only_feeds_without_a_folder", "[opml_import]") {
    StorageFixture fixture;
    const qint64 mine = addFolder(fixture, QStringLiteral("Mine"));
    Feed filed;
    filed.url = QStringLiteral("https://dup.example/feed");
    filed.folderId = mine;
    fixture.addFeed(filed);
    Feed loose;
    loose.url = QStringLiteral("https://dup.example/other");
    loose.title = QStringLiteral("Kept title");
    loose.etag = QStringLiteral("\"v1\"");
    const qint64 looseId = fixture.addFeed(loose);

    OpmlService service(fixture.engine());
    const ImportReport report = wait(service.import(readCorpus("opml/duplicates.opml"), kNow));
    CHECK(report.importedCount == 0);
    CHECK(report.skippedDuplicateCount == 3);
    CHECK(report.assignedFolderCount == 1);
    const Subscriptions stored = subscriptions(fixture);
    CHECK(stored.folderOf.value(QStringLiteral("https://dup.example/feed")) ==
          QStringLiteral("Mine"));
    CHECK(stored.folderOf.value(QStringLiteral("https://dup.example/other")) ==
          QStringLiteral("B"));
    CHECK(fixture.feed(looseId).title == QStringLiteral("Kept title"));
    CHECK(fixture.feed(looseId).etag == QStringLiteral("\"v1\""));
}

TEST_CASE("test_opml_import_staggers_the_first_fetch", "[opml_import]") {
    StorageFixture fixture;
    OpmlService service(fixture.engine());
    const ImportReport report = wait(service.import(flatOpml(45), kNow));
    CHECK(report.importedCount == 45);
    const Subscriptions stored = subscriptions(fixture);
    const auto due = [&](int index) {
        return stored.feeds.value(QStringLiteral("https://many.example/%1").arg(index)).nextFetchAt;
    };
    CHECK(due(0) == kNow);
    CHECK(due(19) == kNow);
    CHECK(due(20) == kNow + 15);
    CHECK(due(39) == kNow + 15);
    CHECK(due(40) == kNow + 30);
    CHECK(stored.feeds.value(QStringLiteral("https://many.example/7")).position == 7);
}

TEST_CASE("test_opml_import_rolls_back_when_the_database_fails", "[opml_import]") {
    StorageFixture fixture;
    fixture.run([](StorageContext& context) {
        tide::storage::Statement trigger(
            context.db,
            "CREATE TRIGGER fail_one BEFORE INSERT ON feed WHEN NEW.url LIKE '%/rss' "
            "BEGIN SELECT RAISE(ABORT, 'disk says no'); END",
            "test trigger");
        StorageFixture::check(trigger.failure());
        bool row = false;
        StorageFixture::check(trigger.step(&row));
        return 0;
    });
    OpmlService service(fixture.engine());
    const ImportReport report = wait(service.import(readCorpus("opml/feeder_export.opml"), kNow));
    CHECK(report.error.contains(QStringLiteral("disk says no")));
    CHECK(report.importedCount == 0);
    const Subscriptions stored = subscriptions(fixture);
    CHECK(stored.folders.isEmpty());
    CHECK(stored.feeds.isEmpty());
}

TEST_CASE("test_opml_import_emits_one_change_signal", "[opml_import]") {
    StorageFixture fixture;
    QSignalSpy spy(fixture.engine().storageSignals(), &StorageSignals::feedsChanged);
    OpmlService service(fixture.engine());
    wait(service.import(flatOpml(30), kNow));
    REQUIRE((spy.count() > 0 || spy.wait(5000)));
    wait(service.import(flatOpml(30), kNow));
    spy.wait(100);
    // The second import changed nothing.
    CHECK(spy.count() == 1);
}

TEST_CASE("test_opml_import_reports_unreadable_files", "[opml_import]") {
    StorageFixture fixture;
    OpmlService service(fixture.engine());
    CHECK(wait(service.importFile(fixture.filePath(QStringLiteral("missing.opml"))))
              .error.startsWith(QStringLiteral("The file could not be read")));
    CHECK(wait(service.import("<html/>")).error ==
          QStringLiteral("The file is not an OPML document"));
    const ImportReport fromFile = wait(service.importFile(
        QStringLiteral(TIDE_SOURCE_DIR "/tests/corpus/opml/feeder_export.opml"), kNow));
    CHECK(fromFile.importedCount == 4);
}

TEST_CASE("test_opml_import_is_canceled_after_the_engine_closes", "[opml_import]") {
    StorageFixture fixture;
    fixture.engine().close();
    OpmlService service(fixture.engine());
    QFuture<ImportReport> future = service.import(flatOpml(3), kNow);
    future.waitForFinished();
    CHECK(future.isCanceled());
}

TEST_CASE("test_opml_import_survives_the_service_going_away", "[opml_import]") {
    StorageFixture fixture;
    QFuture<ImportReport> future;
    {
        OpmlService service(fixture.engine());
        future = service.import(flatOpml(500), kNow);
    }
    CHECK(wait(future).importedCount == 500);
}
