// PublishService: what each source and format writes, which folders it refuses, and when a change
// publishes by itself.
#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include "core/feed_parser.h"
#include "services/publish_service.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/saved_search_repository.h"
#include "storage/repositories/tag_repository.h"
#include "support/sanitizer.h"
#include "support/storage_fixture.h"
#include "integration/area_helpers.h"

namespace tide {
namespace {

using Source = storage::PublishTarget::Source;
constexpr qint64 kNow = 1'798'000'000;

struct Publisher {
    test::StorageFixture sf;
    QTemporaryDir out;
    services::PublishService service{sf.engine()};
    int targets = 0;

    Publisher() { service.setClock([] { return kNow; }); }

    qint64 folder(const QString& name, std::optional<qint64> parent = std::nullopt) {
        return sf.run([&](storage::StorageContext& ctx) {
            Folder folder;
            folder.name = name;
            folder.parentId = parent;
            qint64 id = 0;
            test::StorageFixture::check(storage::FolderRepository(ctx.db).insert(folder, &id));
            return id;
        });
    }
    qint64 feed(const QString& name, std::optional<qint64> folderId = std::nullopt) {
        Feed feed = test::feedNamed(name);
        feed.folderId = folderId;
        return sf.addFeed(feed);
    }
    qint64 article(qint64 feedId, const QString& guid, const QString& title, qint64 publishedAt,
                   const QString& text = QStringLiteral("Body")) {
        storage::IngestArticle article = test::article(guid, title, text);
        article.publishedAt = publishedAt;
        return test::addArticle(sf, feedId, article);
    }
    storage::PublishTarget target(const QString& directory = {}) {
        storage::PublishTarget target;
        target.name = QStringLiteral("List %1").arg(++targets);  // Names are unique.
        target.outputDir = directory.isEmpty() ? out.path() : directory;
        return target;
    }
    services::PublishResult publish(const storage::PublishTarget& target) {
        const qint64 id = test::finished(service.addTarget(target));
        REQUIRE(id > 0);
        return test::finished(service.publishTarget(id));
    }
    QByteArray read(const QString& name, const QString& directory = {}) {
        QFile file(QDir(directory.isEmpty() ? out.path() : directory).filePath(name));
        if (!file.open(QIODevice::ReadOnly)) return {};
        return file.readAll();
    }
    ParseResult parsed(const QString& directory = {}) {
        const HttpMeta meta{QUrl(QStringLiteral("https://published.invalid/feed.xml")),
                            QStringLiteral("application/rss+xml"), kNow};
        return core::FeedParser::parse(read(QStringLiteral("feed.xml"), directory), meta);
    }
    QStringList titles(const QString& directory = {}) {
        QStringList titles;
        for (const auto& item : parsed(directory).feed.items) titles.append(item.title);
        return titles;
    }
};

}  // namespace

TEST_CASE("each publish format writes its own files", "[publish]") {
    struct Case {
        bool rss;
        bool html;
        bool json;
        QStringList files;
    };
    const QVector<Case> cases{
        {true, false, false, {"feed.xml"}},
        {false, true, false, {"embed.html", "index.html"}},
        {true, true, false, {"embed.html", "feed.xml", "index.html"}},
        {true, false, true, {"feed.json", "feed.xml"}},
    };
    Publisher p;
    p.article(p.feed(QStringLiteral("a")), QStringLiteral("g1"), QStringLiteral("One"), kNow - 10);
    for (const Case& c : cases) {
        QTemporaryDir directory;
        storage::PublishTarget target = p.target(directory.path());
        target.rss = c.rss;
        target.html = c.html;
        target.jsonFeed = c.json;
        const auto result = p.publish(target);
        CHECK(result.ok);
        CHECK(QDir(directory.path()).entryList(QDir::Files, QDir::Name) == c.files);
    }
}

TEST_CASE("each publish source selects its own articles", "[publish]") {
    Publisher p;
    const qint64 tech = p.folder(QStringLiteral("Tech"));
    const qint64 nested = p.folder(QStringLiteral("Nested"), tech);
    const qint64 top = p.article(p.feed(QStringLiteral("top"), tech), QStringLiteral("g1"),
                                 QStringLiteral("In folder"), kNow - 30);
    p.article(p.feed(QStringLiteral("deep"), nested), QStringLiteral("g2"),
              QStringLiteral("In subfolder"), kNow - 20);
    p.article(p.feed(QStringLiteral("loose")), QStringLiteral("g3"), QStringLiteral("Zebra news"),
              kNow - 10);
    qint64 tag = 0;
    qint64 search = 0;
    p.sf.run([&](storage::StorageContext& ctx) {
        test::StorageFixture::check(
            storage::TagRepository(ctx.db).insert(QStringLiteral("keep"), {}, &tag));
        test::StorageFixture::check(storage::TagRepository(ctx.db).attach(top, tag));
        storage::SavedSearch saved;
        saved.name = QStringLiteral("Zebras");
        saved.query = QStringLiteral("zebra");
        saved.createdAt = kNow;
        test::StorageFixture::check(
            storage::SavedSearchRepository(ctx.db).insert(saved, &search));
        return true;
    });

    const auto published = [&](Source source, qint64 sourceId) {
        QTemporaryDir directory;
        storage::PublishTarget target = p.target(directory.path());
        target.source = source;
        target.sourceId = sourceId;
        CHECK(p.publish(target).ok);
        return p.titles(directory.path());
    };
    CHECK(published(Source::All, 0) == QStringList{"Zebra news", "In subfolder", "In folder"});
    CHECK(published(Source::Folder, tech) == QStringList{"In subfolder", "In folder"});
    CHECK(published(Source::Tag, tag) == QStringList{"In folder"});
    CHECK(published(Source::SavedSearch, search) == QStringList{"Zebra news"});

    const auto names = test::finished(p.service.sources());
    REQUIRE(names.folders.size() == 2);
    CHECK(std::any_of(names.folders.begin(), names.folders.end(), [](const auto& folder) {
        return folder.name == QStringLiteral("Tech / Nested");
    }));
    CHECK(names.tags.size() == 1);
    CHECK(names.savedSearches.size() == 1);
}

TEST_CASE("a source that no longer exists leaves the published files alone", "[publish]") {
    Publisher p;
    p.article(p.feed(QStringLiteral("a")), QStringLiteral("g1"), QStringLiteral("One"), kNow - 10);
    QFile previous(p.out.filePath(QStringLiteral("feed.xml")));
    REQUIRE(previous.open(QIODevice::WriteOnly));
    previous.write("previous");
    previous.close();

    for (const Source source : {Source::Folder, Source::Tag, Source::SavedSearch}) {
        storage::PublishTarget target = p.target();
        target.source = source;
        target.sourceId = 4711;
        const auto result = p.publish(target);
        CHECK_FALSE(result.ok);
        CHECK(result.error.contains(QStringLiteral("not found")));
    }
    CHECK(p.read(QStringLiteral("feed.xml")) == "previous");
}

TEST_CASE("max items keeps the newest, and text survives the round trip", "[publish]") {
    Publisher p;
    const qint64 feed = p.feed(QStringLiteral("a"));
    QStringList newest;
    for (int i = 0; i < 12; ++i) {
        const QString title = QStringLiteral("Ünïcode ]]> x < y & z 🎉 %1").arg(i);
        p.article(feed, QStringLiteral("g%1").arg(i), title, kNow - 1000 + i);
        newest.prepend(title);
    }

    storage::PublishTarget target = p.target();
    target.maxItems = 100;
    REQUIRE(p.publish(target).itemCount == 12);
    INFO(p.titles().join(QStringLiteral(" | ")).toStdString());
    CHECK(p.titles() == newest);
    CHECK(p.parsed().feed.items.first().url == QUrl(QStringLiteral("https://example.com/g11")));
    // No address is made up for the channel.
    CHECK_FALSE(p.read(QStringLiteral("feed.xml")).contains("tide.local"));

    const QByteArray html = p.read(QStringLiteral("index.html"));
    for (const char* external : {"src=", "<link", "<script", "url(", "@import"}) {
        CHECK_FALSE(html.contains(external));
    }

    QTemporaryDir directory;
    target.name = QStringLiteral("Ten");
    target.outputDir = directory.path();
    target.maxItems = 10;
    REQUIRE(p.publish(target).itemCount == 10);
    CHECK(p.titles(directory.path()) == newest.mid(0, 10));
}

TEST_CASE("an unsafe output folder is refused with the reason", "[publish]") {
    Publisher p;
    const QDir root(p.out.path());
    REQUIRE(root.mkdir(QStringLiteral("real")));
    REQUIRE(QFile::link(root.filePath(QStringLiteral("real")),
                        root.filePath(QStringLiteral("link"))));
    QFile file(root.filePath(QStringLiteral("file")));
    REQUIRE(file.open(QIODevice::WriteOnly));
    file.close();

    for (const QString& path :
         {root.filePath(QStringLiteral("link")), root.filePath(QStringLiteral("file")),
          p.out.path() + QStringLiteral("/real/../.."), QStringLiteral("relative/folder"),
          QString()}) {
        QString reason;
        CHECK_FALSE(services::PublishService::isSafeOutputDir(path, &reason));
        CHECK_FALSE(reason.isEmpty());
        CHECK(test::finished(p.service.addTarget(p.target(path.isEmpty() ? QStringLiteral(" ")
                                                                          : path)))
              == 0);
    }
    CHECK(QDir(root.filePath(QStringLiteral("real"))).entryList(QDir::Files).isEmpty());
}

TEST_CASE("steady commits cannot postpone publishing on change", "[publish]") {
    Publisher p;
    const qint64 feed = p.feed(QStringLiteral("a"));
    const qint64 article =
        p.article(feed, QStringLiteral("g1"), QStringLiteral("One"), kNow - 10);
    REQUIRE(test::finished(p.service.addTarget(p.target())) > 0);
    p.service.setDebounceMs(200);
    QSignalSpy published(&p.service, &services::PublishService::published);

    // A commit every 20 ms: a debounce that restarts each time would never fire.
    QElapsedTimer timer;
    timer.start();
    while (published.isEmpty() && timer.elapsed() < 5000 * test::kTimeScale) {
        p.service.articlesCommitted({feed, false, {article}, {}, {}});
        QTest::qWait(20);
    }
    CHECK_FALSE(published.isEmpty());
}

TEST_CASE("a burst of commits publishes once", "[publish]") {
    Publisher p;
    const qint64 feed = p.feed(QStringLiteral("a"));
    const qint64 article =
        p.article(feed, QStringLiteral("g1"), QStringLiteral("One"), kNow - 10);
    REQUIRE(test::finished(p.service.addTarget(p.target())) > 0);
    p.service.setDebounceMs(100);
    QSignalSpy published(&p.service, &services::PublishService::published);
    for (int i = 0; i < 5; ++i) p.service.articlesCommitted({feed, false, {article}, {}, {}});
    REQUIRE(test::waitFor([&] { return published.count() == 1; }, 5000 * test::kTimeScale));
    QTest::qWait(400);
    CHECK(published.count() == 1);
}

TEST_CASE("only a commit the target would show publishes it", "[publish]") {
    Publisher p;
    const qint64 folder = p.folder(QStringLiteral("Tech"));
    const qint64 inside = p.feed(QStringLiteral("inside"), folder);
    const qint64 outside = p.feed(QStringLiteral("outside"));
    const qint64 in = p.article(inside, QStringLiteral("g1"), QStringLiteral("In"), kNow - 20);
    const qint64 away = p.article(outside, QStringLiteral("g2"), QStringLiteral("Out"), kNow - 10);
    storage::PublishTarget target = p.target();
    target.source = Source::Folder;
    target.sourceId = folder;
    REQUIRE(test::finished(p.service.addTarget(target)) > 0);
    p.service.setDebounceMs(50);
    QSignalSpy published(&p.service, &services::PublishService::published);

    p.service.articlesCommitted({outside, false, {away}, {}, {}});
    QTest::qWait(500 * test::kTimeScale);
    CHECK(published.isEmpty());

    p.service.articlesCommitted({inside, false, {}, {in}, {}});
    CHECK(test::waitFor([&] { return published.count() == 1; }, 5000 * test::kTimeScale));
}

TEST_CASE("an edit by hand republishes tag targets and nothing else", "[publish]") {
    Publisher p;
    const qint64 feed = p.feed(QStringLiteral("a"));
    const qint64 article =
        p.article(feed, QStringLiteral("g1"), QStringLiteral("One"), kNow - 10);
    p.service.setDebounceMs(50);
    QSignalSpy published(&p.service, &services::PublishService::published);

    REQUIRE(test::finished(p.service.addTarget(p.target())) > 0);  // All posts.
    p.service.articlesEdited({article});
    QTest::qWait(500 * test::kTimeScale);
    CHECK(published.isEmpty());

    storage::PublishTarget tagged = p.target();
    tagged.source = Source::Tag;
    p.sf.run([&](storage::StorageContext& ctx) {
        test::StorageFixture::check(
            storage::TagRepository(ctx.db).insert(QStringLiteral("keep"), {}, &tagged.sourceId));
        test::StorageFixture::check(storage::TagRepository(ctx.db).attach(article, tagged.sourceId));
        return true;
    });
    REQUIRE(test::finished(p.service.addTarget(tagged)) > 0);
    p.service.articlesEdited({article});
    CHECK(test::waitFor([&] { return published.count() == 1; }, 5000 * test::kTimeScale));
}

}  // namespace tide
