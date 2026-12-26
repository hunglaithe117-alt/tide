#include <QDateTime>
#include <QSignalSpy>

#include <catch2/catch_test_macros.hpp>

#include "services/briefing_service.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/statement.h"
#include "storage/repositories/tag_repository.h"
#include "support/storage_fixture.h"

using namespace tide;
using services::Briefing;
using services::BriefingGrouping;
using services::BriefingService;
using services::BriefingWindow;
using test::StorageFixture;

namespace {

std::optional<storage::StorageError> execSql(storage::Database& db, const QString& sql) {
    storage::Statement statement(db, sql, "test");
    if (statement.failure()) return statement.failure();
    bool row = false;
    return statement.step(&row);
}

// Local noon, so "today" and "last 24 hours" differ by twelve hours on any machine.
qint64 noon() {
    return QDateTime(QDate(2026, 3, 10), QTime(12, 0)).toSecsSinceEpoch();
}
constexpr qint64 kHour = 3600;

qint64 addFolder(StorageFixture& fixture, const QString& name,
                 std::optional<qint64> parent = std::nullopt, int position = 0) {
    return fixture.run([&](storage::StorageContext& context) {
        Folder folder;
        folder.name = name;
        folder.parentId = parent;
        folder.position = position;
        qint64 id = 0;
        StorageFixture::check(storage::FolderRepository(context.db).insert(folder, &id));
        return id;
    });
}

qint64 addFeedIn(StorageFixture& fixture, const QString& name, std::optional<qint64> folder,
                 int position = 0) {
    Feed feed;
    feed.url = QStringLiteral("https://%1.example/feed").arg(name.toLower());
    feed.title = name;
    feed.folderId = folder;
    feed.position = position;
    return fixture.addFeed(feed);
}

qint64 addArticle(StorageFixture& fixture, qint64 feedId, const QString& title,
                  qint64 publishedAt) {
    return fixture.run([&](storage::StorageContext& context) {
        storage::IngestArticle article;
        article.guid = title;
        article.title = title;
        article.hash = title;
        article.contentText = title;
        article.publishedAt = publishedAt;
        storage::UpsertOutcome outcome;
        StorageFixture::check(storage::ArticleRepository(context.db)
                                  .upsert(feedId, article, publishedAt, 0, &outcome));
        return outcome.id;
    });
}

template <typename Fn>
void onArticles(StorageFixture& fixture, Fn&& fn) {
    fixture.run([&](storage::StorageContext& context) {
        storage::ArticleRepository articles(context.db);
        StorageFixture::check(fn(articles));
        return true;
    });
}

Briefing build(BriefingService& service, BriefingWindow window,
               BriefingGrouping grouping = BriefingGrouping::FolderAndFeed) {
    auto future = service.build(window, grouping);
    future.waitForFinished();
    const Briefing briefing = future.result();
    REQUIRE(briefing.error.isEmpty());
    return briefing;
}

QStringList titles(const services::BriefingGroup& group) {
    QStringList result;
    for (const ArticleListItem& item : group.items) result << item.title;
    return result;
}

}  // namespace

TEST_CASE("Briefing groups articles by folder, then feed, in sidebar order", "[briefing]") {
    StorageFixture fixture;
    const qint64 zebra = addFolder(fixture, QStringLiteral("Zebra"), std::nullopt, 0);
    const qint64 apple = addFolder(fixture, QStringLiteral("Apple"), std::nullopt, 1);
    const qint64 nested = addFolder(fixture, QStringLiteral("Deep"), zebra);
    const QVector<qint64> feeds = {
        addFeedIn(fixture, QStringLiteral("Second"), zebra, 1),
        addFeedIn(fixture, QStringLiteral("First"), zebra, 0),
        addFeedIn(fixture, QStringLiteral("Nested"), nested),
        addFeedIn(fixture, QStringLiteral("Other"), apple),
        addFeedIn(fixture, QStringLiteral("Loose"), std::nullopt),
    };
    for (int index = 0; index < 30; ++index) {
        addArticle(fixture, feeds.at(index % 5), QStringLiteral("a%1").arg(index),
                   noon() - index * 60);
    }

    BriefingService service(fixture.engine(), [] { return noon(); });
    const Briefing briefing = build(service, BriefingWindow::Today);

    CHECK(briefing.articleCount == 30);
    CHECK(briefing.unreadCount == 30);
    CHECK_FALSE(briefing.truncated);
    REQUIRE(briefing.sections.size() == 4);
    CHECK(briefing.sections.at(0).title == QStringLiteral("Zebra"));
    CHECK(briefing.sections.at(1).title == QStringLiteral("Zebra / Deep"));
    CHECK(briefing.sections.at(2).title == QStringLiteral("Apple"));
    CHECK(briefing.sections.at(3).key == QStringLiteral("unfiled"));

    const auto& first = briefing.sections.at(0).groups;
    REQUIRE(first.size() == 2);
    CHECK(first.at(0).title == QStringLiteral("First"));
    CHECK(first.at(1).title == QStringLiteral("Second"));
    CHECK(first.at(0).items.size() == 6);
    CHECK(first.at(0).unread == 6);
}

TEST_CASE("Briefing puts starred articles first, then tagged ones, then newest", "[briefing]") {
    StorageFixture fixture;
    const qint64 feed = addFeedIn(fixture, QStringLiteral("Feed"), std::nullopt);
    addArticle(fixture, feed, QStringLiteral("newest"), noon() - 10);
    const qint64 tagged = addArticle(fixture, feed, QStringLiteral("tagged"), noon() - 20);
    const qint64 starred = addArticle(fixture, feed, QStringLiteral("starred"), noon() - 30);
    addArticle(fixture, feed, QStringLiteral("oldest"), noon() - 40);
    onArticles(fixture, [&](auto& articles) { return articles.setStarred(starred, true); });
    fixture.run([&](storage::StorageContext& context) {
        storage::TagRepository tags(context.db);
        qint64 tag = 0;
        StorageFixture::check(tags.insert(QStringLiteral("Rust"), {}, &tag));
        StorageFixture::check(tags.attach(tagged, tag));
        return true;
    });

    BriefingService service(fixture.engine(), [] { return noon(); });
    const Briefing briefing = build(service, BriefingWindow::Today);
    REQUIRE(briefing.sections.size() == 1);
    CHECK(titles(briefing.sections.at(0).groups.at(0)) ==
          QStringList{QStringLiteral("starred"), QStringLiteral("tagged"), QStringLiteral("newest"),
                      QStringLiteral("oldest")});
}

TEST_CASE("Briefing windows include their first second and nothing older", "[briefing]") {
    StorageFixture fixture;
    const qint64 feed = addFeedIn(fixture, QStringLiteral("Feed"), std::nullopt);
    const qint64 midnight = QDate(2026, 3, 10).startOfDay().toSecsSinceEpoch();
    addArticle(fixture, feed, QStringLiteral("at midnight"), midnight);
    addArticle(fixture, feed, QStringLiteral("before midnight"), midnight - 1);
    addArticle(fixture, feed, QStringLiteral("a day ago"), noon() - 24 * kHour);
    addArticle(fixture, feed, QStringLiteral("just over a day ago"), noon() - 24 * kHour - 1);
    addArticle(fixture, feed, QStringLiteral("a week ago"), noon() - 7 * 24 * kHour);
    addArticle(fixture, feed, QStringLiteral("too old"), noon() - 7 * 24 * kHour - 1);
    const qint64 hidden = addArticle(fixture, feed, QStringLiteral("hidden"), noon());
    onArticles(fixture, [&](auto& articles) { return articles.setHidden(hidden, true); });

    BriefingService service(fixture.engine(), [] { return noon(); });
    CHECK(build(service, BriefingWindow::Today).articleCount == 1);
    CHECK(build(service, BriefingWindow::Last24Hours).articleCount == 3);
    CHECK(build(service, BriefingWindow::Last7Days).articleCount == 5);
}

TEST_CASE("An empty briefing has no sections in either grouping", "[briefing]") {
    StorageFixture fixture;
    addFeedIn(fixture, QStringLiteral("Quiet"), std::nullopt);
    BriefingService service(fixture.engine(), [] { return noon(); });
    CHECK(build(service, BriefingWindow::Today).sections.isEmpty());
    CHECK(build(service, BriefingWindow::Today, BriefingGrouping::Tag).sections.isEmpty());
}

TEST_CASE("Briefing by tag lists an article under each of its tags", "[briefing]") {
    StorageFixture fixture;
    const qint64 feed = addFeedIn(fixture, QStringLiteral("Feed"), std::nullopt);
    const qint64 both = addArticle(fixture, feed, QStringLiteral("both"), noon() - 1);
    const qint64 one = addArticle(fixture, feed, QStringLiteral("one"), noon() - 2);
    addArticle(fixture, feed, QStringLiteral("none"), noon() - 3);
    fixture.run([&](storage::StorageContext& context) {
        storage::TagRepository tags(context.db);
        qint64 beta = 0;
        qint64 alpha = 0;
        qint64 unused = 0;
        StorageFixture::check(tags.insert(QStringLiteral("beta"), {}, &beta));
        StorageFixture::check(tags.insert(QStringLiteral("Alpha"), {}, &alpha));
        StorageFixture::check(tags.insert(QStringLiteral("unused"), {}, &unused));
        StorageFixture::check(tags.attach(both, beta));
        StorageFixture::check(tags.attach(both, alpha));
        StorageFixture::check(tags.attach(one, beta));
        return true;
    });

    BriefingService service(fixture.engine(), [] { return noon(); });
    const Briefing briefing = build(service, BriefingWindow::Today, BriefingGrouping::Tag);
    CHECK(briefing.articleCount == 3);
    REQUIRE(briefing.sections.size() == 1);
    const auto& groups = briefing.sections.at(0).groups;
    REQUIRE(groups.size() == 3);
    CHECK(groups.at(0).title == QStringLiteral("Alpha"));
    CHECK(titles(groups.at(0)) == QStringList{QStringLiteral("both")});
    CHECK(titles(groups.at(1)) == QStringList{QStringLiteral("both"), QStringLiteral("one")});
    CHECK(groups.at(2).key == QStringLiteral("untagged"));
    CHECK(titles(groups.at(2)) == QStringList{QStringLiteral("none")});
}

TEST_CASE("Briefing announces article changes and its groups name their articles", "[briefing]") {
    StorageFixture fixture;
    const qint64 feed = addFeedIn(fixture, QStringLiteral("Feed"), std::nullopt, 0);
    const qint64 other = addFeedIn(fixture, QStringLiteral("Other"), std::nullopt, 1);
    const qint64 read = addArticle(fixture, feed, QStringLiteral("read"), noon() - 1);
    const qint64 unread = addArticle(fixture, feed, QStringLiteral("unread"), noon() - 2);
    addArticle(fixture, other, QStringLiteral("elsewhere"), noon());

    BriefingService service(fixture.engine(), [] { return noon(); });
    QSignalSpy changed(&service, &BriefingService::changed);
    fixture.run([&](storage::StorageContext& context) {
        StorageFixture::check(storage::ArticleRepository(context.db).setRead(read, true, 7));
        context.deltas.updated({read});
        return true;
    });
    CHECK(changed.wait(3000));

    const auto groups = build(service, BriefingWindow::Today).sections.at(0).groups;
    CHECK(groups.at(0).articleIds() == QVector<qint64>{read, unread});
    CHECK(groups.at(0).unread == 1);
    CHECK(groups.at(1).unread == 1);
}

TEST_CASE("A briefing over the article cap keeps the newest and says so", "[briefing]") {
    StorageFixture fixture;
    const qint64 feed = addFeedIn(fixture, QStringLiteral("Firehose"), std::nullopt);
    fixture.run([&](storage::StorageContext& context) {
        StorageFixture::check(execSql(
            context.db,
            QStringLiteral("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n "
                           "WHERE i < %1) INSERT INTO article (feed_id, guid, published_at, "
                           "fetched_at, hash) SELECT %2, 'g' || i, %3 - i, %3, 'h' || i FROM n")
                .arg(services::kMaxBriefingArticles + 1)
                .arg(feed)
                .arg(noon())));
        return true;
    });
    BriefingService service(fixture.engine(), [] { return noon(); });
    const Briefing briefing = build(service, BriefingWindow::Today);
    CHECK(briefing.truncated);
    CHECK(briefing.articleCount == services::kMaxBriefingArticles);
    CHECK(briefing.sections.at(0).groups.at(0).items.first().publishedAt == noon() - 1);
}
