// PublishService: a folder survives the round trip through feed.xml (T7.6 a, b), and a process
// killed while writing leaves the previous file as it was (d).
#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>

#include <csignal>

#include <sys/resource.h>

#include "core/feed_parser.h"
#include "integration/area_helpers.h"
#include "services/publish_service.h"
#include "storage/repositories/folder_repository.h"

namespace tide {
namespace {

using test::finished;

constexpr qint64 kNow = 1'798'000'000;
constexpr char kOutputVariable[] = "TIDE_TEST_PUBLISH_DIR";
constexpr rlim_t kFileSizeLimit = 100 * 1024;
const QByteArray kPrevious = "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel>"
                             "<title>the previous feed</title></channel></rss>";

QByteArray contentsOf(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

}  // namespace

TEST_CASE("a folder of 12 articles re-parses with the same titles, links and text", "[publish]") {
    test::StorageFixture storage;
    QTemporaryDir out;
    const qint64 folderId = storage.run([&](storage::StorageContext& context) {
        Folder folder;
        folder.name = QStringLiteral("Twelve");
        qint64 id = 0;
        test::StorageFixture::check(storage::FolderRepository(context.db).insert(folder, &id));
        return id;
    });
    Feed feed = test::feedNamed(QStringLiteral("a"));
    feed.folderId = folderId;
    const qint64 feedId = storage.addFeed(feed);
    test::addArticle(storage, storage.addFeed(test::feedNamed(QStringLiteral("elsewhere"))),
                     test::article(QStringLiteral("x"), QStringLiteral("Not in the folder")));
    const auto text = [](int i) {
        return QStringLiteral("Body %1 ]]> <![CDATA[ a < b & c \u2014 ti\u1ebfng Vi\u1ec7t "
                              "\U0001F389").arg(i);
    };
    for (int i = 0; i < 12; ++i) {
        storage::IngestArticle article = test::article(
            QStringLiteral("g%1").arg(i), QStringLiteral("Title %1").arg(i), text(i));
        article.publishedAt = kNow - 100 + i;
        test::addArticle(storage, feedId, article);
    }

    services::PublishService service(storage.engine());
    service.setClock([] { return kNow; });
    storage::PublishTarget target;
    target.name = QStringLiteral("Folder");
    target.source = storage::PublishTarget::Source::Folder;
    target.sourceId = folderId;
    target.outputDir = out.path();
    const qint64 targetId = finished(service.addTarget(target));
    REQUIRE(targetId > 0);
    REQUIRE(finished(service.publishTarget(targetId)).itemCount == 12);

    const HttpMeta meta{QUrl(QStringLiteral("https://published.invalid/feed.xml")),
                        QStringLiteral("application/rss+xml"), kNow};
    const ParseResult parsed =
        core::FeedParser::parse(contentsOf(out.filePath(QStringLiteral("feed.xml"))), meta);
    REQUIRE(parsed.ok);
    REQUIRE(parsed.feed.items.size() == 12);
    for (int row = 0; row < 12; ++row) {
        const int i = 11 - row;  // Newest first.
        const ParsedItem& item = parsed.feed.items[row];
        CHECK(item.title == QStringLiteral("Title %1").arg(i));
        CHECK(item.url == QUrl(QStringLiteral("https://example.com/g%1").arg(i)));
        INFO(item.summary.toStdString());
        CHECK(item.summary == text(i));
    }
}

// Run only by the case below, in its own process.
TEST_CASE("child: die while publishing", "[.][publish_child]") {
    const QString output = qEnvironmentVariable(kOutputVariable);
    if (output.isEmpty()) return;
    test::StorageFixture storage;
    const qint64 feedId = storage.addFeed(test::feedNamed(QStringLiteral("a")));
    for (int i = 0; i < 100; ++i) {
        test::addArticle(storage, feedId,
                         test::article(QStringLiteral("g%1").arg(i), QStringLiteral("Title"),
                                       QStringLiteral("long text ").repeated(200)));
    }
    services::PublishService service(storage.engine());
    storage::PublishTarget target;
    target.name = QStringLiteral("All");
    target.outputDir = output;
    const qint64 targetId = finished(service.addTarget(target));
    REQUIRE(targetId > 0);

    // The first write past this size kills the process, in the middle of feed.xml. SIGKILL, so
    // that nothing gets to clean up.
    std::signal(SIGXFSZ, [](int) { std::raise(SIGKILL); });
    rlimit limit{};
    REQUIRE(getrlimit(RLIMIT_FSIZE, &limit) == 0);
    limit.rlim_cur = kFileSizeLimit;
    REQUIRE(setrlimit(RLIMIT_FSIZE, &limit) == 0);
    finished(service.publishTarget(targetId));
    FAIL("the process survived writing past its file size limit");
}

TEST_CASE("a process killed while writing leaves the previous feed.xml", "[publish]") {
    QTemporaryDir out;
    const QString feedPath = out.filePath(QStringLiteral("feed.xml"));
    {
        QFile file(feedPath);
        REQUIRE(file.open(QIODevice::WriteOnly));
        REQUIRE(file.write(kPrevious) == kPrevious.size());
    }

    QProcess child;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QLatin1String(kOutputVariable), out.path());
    child.setProcessEnvironment(environment);
    child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("[publish_child]")});
    REQUIRE(child.waitForFinished(60'000 * test::kTimeScale));
    INFO(child.readAllStandardOutput().toStdString());
    REQUIRE(child.exitStatus() == QProcess::CrashExit);

    // On filesystems without O_TMPFILE, the unfinished temporary file is still there (<= 100 KB).
    // On Linux filesystems supporting O_TMPFILE (e.g. ext4), QSaveFile uses an unnamed inode that
    // the kernel reaps on SIGKILL, leaving 0 entries while preserving feed.xml intact.
    const QStringList left = QDir(out.path()).entryList({QStringLiteral("feed.xml.*")}, QDir::Files);
#if defined(Q_OS_LINUX)
    REQUIRE(left.size() <= 1);
#else
    REQUIRE(left.size() == 1);
#endif
    if (!left.isEmpty()) {
        CHECK(QFileInfo(out.filePath(left.first())).size() <= qint64{kFileSizeLimit});
    }
    CHECK(contentsOf(feedPath) == kPrevious);
}

}  // namespace tide
