#include <QCoreApplication>
#include <QDateTime>
#include <QSignalSpy>

#include <catch2/catch_test_macros.hpp>

#include "services/dashboard_service.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/statement.h"
#include "storage/repositories/tag_repository.h"
#include "support/storage_fixture.h"

using namespace tide;
using services::DashboardCard;
using services::DashboardService;
using services::DashboardSnapshot;
using services::DashboardSource;
using storage::DashboardWidget;
using storage::DashboardWidgetKind;
using test::StorageFixture;

namespace {

std::optional<storage::StorageError> execSql(storage::Database& db, const QString& sql) {
    storage::Statement statement(db, sql, "test");
    if (statement.failure()) return statement.failure();
    bool row = false;
    return statement.step(&row);
}

qint64 noon() {
    return QDateTime(QDate(2026, 3, 10), QTime(12, 0)).toSecsSinceEpoch();
}

// Results that hop back to the UI thread need an event loop.
template <typename T>
T await(QFuture<T> future) {
    while (!future.isFinished()) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return future.result();
}

struct Library {
    qint64 parent = 0;
    qint64 child = 0;
    qint64 feedA = 0;  // In `parent`.
    qint64 feedB = 0;  // In `child`.
    qint64 feedC = 0;  // In no folder.
    qint64 tag = 0;
    qint64 search = 0;
};

qint64 addArticle(storage::Database& db, qint64 feedId, const QString& title, qint64 publishedAt) {
    storage::IngestArticle article;
    article.guid = title;
    article.title = title;
    article.hash = title;
    article.contentText = title;
    article.publishedAt = publishedAt;
    storage::UpsertOutcome outcome;
    StorageFixture::check(
        storage::ArticleRepository(db).upsert(feedId, article, publishedAt, 0, &outcome));
    return outcome.id;
}

Library makeLibrary(StorageFixture& fixture) {
    Library library;
    fixture.run([&](storage::StorageContext& context) {
        storage::FolderRepository folders(context.db);
        Folder folder;
        folder.name = QStringLiteral("News");
        StorageFixture::check(folders.insert(folder, &library.parent));
        folder.name = QStringLiteral("Tech");
        folder.parentId = library.parent;
        StorageFixture::check(folders.insert(folder, &library.child));
        return true;
    });
    const auto addFeed = [&](const char* name, std::optional<qint64> folder) {
        Feed feed;
        feed.url = QStringLiteral("https://%1.example/feed").arg(QLatin1String(name));
        feed.title = QLatin1String(name);
        feed.folderId = folder;
        return fixture.addFeed(feed);
    };
    library.feedA = addFeed("a", library.parent);
    library.feedB = addFeed("b", library.child);
    library.feedC = addFeed("c", std::nullopt);
    fixture.run([&](storage::StorageContext& context) {
        for (int index = 0; index < 4; ++index) {
            const QString suffix = QString::number(index);
            addArticle(context.db, library.feedA, QStringLiteral("rust ") + suffix, noon() - index);
            addArticle(context.db, library.feedB, QStringLiteral("swift ") + suffix,
                       noon() - 10 - index);
        }
        const qint64 tagged =
            addArticle(context.db, library.feedC, QStringLiteral("rust old"), noon() - 90'000);
        storage::ArticleRepository articles(context.db);
        StorageFixture::check(articles.setStarred(tagged, true));
        storage::TagRepository tags(context.db);
        StorageFixture::check(tags.insert(QStringLiteral("Later"), {}, &library.tag));
        StorageFixture::check(tags.attach(tagged, library.tag));
        storage::SavedSearch search;
        search.name = QStringLiteral("Rusty");
        search.query = QStringLiteral("rust");
        StorageFixture::check(
            storage::SavedSearchRepository(context.db).insert(search, &library.search));
        return true;
    });
    return library;
}

// An already seeded, empty dashboard.
void startEmpty(StorageFixture& fixture) {
    fixture.run([](storage::StorageContext& context) {
        StorageFixture::check(storage::DashboardRepository(context.db).markSeeded());
        return true;
    });
}

void add(DashboardService& service, DashboardWidgetKind kind, qint64 id, const QString& view = {},
         int span = 1, int maxItems = 10) {
    REQUIRE(await(service.add(DashboardSource{kind, id, view}, {}, span, maxItems)).isEmpty());
}

DashboardSnapshot load(DashboardService& service) {
    const DashboardSnapshot snapshot = await(service.load());
    REQUIRE(snapshot.error.isEmpty());
    return snapshot;
}

}  // namespace

TEST_CASE("The dashboard starts with four cards, once", "[dashboard]") {
    StorageFixture fixture;
    DashboardService service(fixture.engine(), [] { return noon(); });
    const DashboardSnapshot first = load(service);
    REQUIRE(first.cards.size() == 4);
    CHECK(first.cards.at(0).title == QStringLiteral("Unread"));
    CHECK(first.cards.at(0).sourceExists);

    for (const DashboardCard& card : first.cards) {
        REQUIRE(await(service.remove(card.widget.id)).isEmpty());
    }
    CHECK(load(service).cards.isEmpty());
}

TEST_CASE("Each kind of card shows its source's newest articles and unread count", "[dashboard]") {
    StorageFixture fixture;
    const Library library = makeLibrary(fixture);
    startEmpty(fixture);
    DashboardService service(fixture.engine(), [] { return noon(); });
    add(service, DashboardWidgetKind::Feed, library.feedA, {}, 1, 2);
    add(service, DashboardWidgetKind::Folder, library.parent, {}, 3);
    add(service, DashboardWidgetKind::Tag, library.tag);
    add(service, DashboardWidgetKind::SavedSearch, library.search);
    add(service, DashboardWidgetKind::SmartView, 0, QStringLiteral("today"));
    add(service, DashboardWidgetKind::SmartView, 0, QStringLiteral("starred"));

    const auto cards = load(service).cards;
    REQUIRE(cards.size() == 6);

    CHECK(cards.at(0).title == QStringLiteral("a"));
    CHECK(cards.at(0).items.size() == 2);  // max_items limits the list, not the count.
    CHECK(cards.at(0).items.first().title == QStringLiteral("rust 0"));
    CHECK(cards.at(0).unreadCount == 4);
    CHECK(cards.at(0).feedIds == QVector<qint64>{library.feedA});

    // A folder covers its subfolders.
    CHECK(cards.at(1).widget.columnSpan == 3);
    CHECK(cards.at(1).unreadCount == 8);
    CHECK(cards.at(1).feedIds == QVector<qint64>{library.feedA, library.feedB});

    CHECK(cards.at(2).title == QStringLiteral("Later"));
    CHECK(cards.at(2).unreadCount == 1);
    CHECK(cards.at(3).title == QStringLiteral("Rusty"));
    CHECK(cards.at(3).items.size() == 5);
    CHECK(cards.at(3).unreadCount == 5);
    CHECK(cards.at(4).items.size() == 8);
    CHECK(cards.at(5).items.size() == 1);
}

TEST_CASE("Reordering cards is stored and survives a reload", "[dashboard]") {
    StorageFixture fixture;
    startEmpty(fixture);
    DashboardService service(fixture.engine(), [] { return noon(); });
    for (const char* view : {"all", "unread", "today", "starred"}) {
        add(service, DashboardWidgetKind::SmartView, 0, QLatin1String(view));
    }
    const auto before = load(service).cards;
    const auto idAt = [&before](int index) { return before.at(index).widget.id; };

    // An unknown id is ignored and a missing one keeps its place after the named ones.
    REQUIRE(await(service.reorder({idAt(3), 9999, idAt(1), idAt(0)})).isEmpty());

    DashboardService reopened(fixture.engine(), [] { return noon(); });
    const auto after = load(reopened).cards;
    REQUIRE(after.size() == 4);
    CHECK(after.at(0).widget.id == idAt(3));
    CHECK(after.at(1).widget.id == idAt(1));
    CHECK(after.at(2).widget.id == idAt(0));
    CHECK(after.at(3).widget.id == idAt(2));
    for (int index = 0; index < 4; ++index) CHECK(after.at(index).widget.position == index);
}

TEST_CASE("A card whose source was deleted says so and does nothing", "[dashboard]") {
    StorageFixture fixture;
    const Library library = makeLibrary(fixture);
    startEmpty(fixture);
    DashboardService service(fixture.engine(), [] { return noon(); });
    add(service, DashboardWidgetKind::Tag, library.tag);
    add(service, DashboardWidgetKind::SmartView, 0, QStringLiteral("no such view"));
    fixture.run([&](storage::StorageContext& context) {
        StorageFixture::check(storage::TagRepository(context.db).remove(library.tag));
        StorageFixture::check(execSql(
            context.db,
            QStringLiteral(
                "INSERT INTO dashboard_widget (kind, title, config_json, position, created_at) "
                "VALUES ('feed', 'Broken', '{not json', 9, 0)")));
        return true;
    });

    const auto cards = load(service).cards;
    REQUIRE(cards.size() == 3);
    for (const DashboardCard& card : cards) {
        CHECK_FALSE(card.sourceExists);
        CHECK(card.items.isEmpty());
        CHECK(card.unreadCount == 0);
        CHECK(await(service.unreadIds(card.widget)).isEmpty());
    }
    CHECK(cards.at(2).title == QStringLiteral("Broken"));
}

TEST_CASE("A card's unread articles cover all of its source and nothing else", "[dashboard]") {
    StorageFixture fixture;
    const Library library = makeLibrary(fixture);
    startEmpty(fixture);
    DashboardService service(fixture.engine(), [] { return noon(); });
    add(service, DashboardWidgetKind::SavedSearch, library.search, {}, 1, 1);
    add(service, DashboardWidgetKind::Folder, library.child);
    add(service, DashboardWidgetKind::Tag, library.tag);

    const auto cards = load(service).cards;
    CHECK(cards.at(0).items.size() == 1);
    CHECK(await(service.unreadIds(cards.at(0).widget)).size() == 5);
    CHECK(await(service.unreadIds(cards.at(1).widget)).size() == 4);

    const QVector<qint64> tagged = await(service.unreadIds(cards.at(2).widget));
    REQUIRE(tagged.size() == 1);
    fixture.run([&](storage::StorageContext& context) {
        StorageFixture::check(storage::ArticleRepository(context.db).setRead(tagged[0], true, 7));
        return true;
    });
    CHECK(await(service.unreadIds(cards.at(2).widget)).isEmpty());
    CHECK(await(service.unreadIds(cards.at(0).widget)).size() == 4);
}

TEST_CASE("A saved search with filters keeps every filter", "[dashboard]") {
    StorageFixture fixture;
    makeLibrary(fixture);
    startEmpty(fixture);
    DashboardService service(fixture.engine(), [] { return noon(); });
    const auto unreadFor = [&](const QString& name, const QString& text) {
        const qint64 id = fixture.run([&](storage::StorageContext& context) {
            storage::SavedSearch search;
            search.name = name;
            search.query = text;
            qint64 created = 0;
            StorageFixture::check(
                storage::SavedSearchRepository(context.db).insert(search, &created));
            return created;
        });
        add(service, DashboardWidgetKind::SavedSearch, id);
        const DashboardCard card = load(service).cards.last();
        CHECK(card.items.size() == card.unreadCount);
        return card.unreadCount;
    };
    CHECK(unreadFor(QStringLiteral("1"), QStringLiteral("folder:News")) == 8);
    CHECK(unreadFor(QStringLiteral("2"), QStringLiteral("rust feed:c")) == 1);
    CHECK(unreadFor(QStringLiteral("3"), QStringLiteral("tag:later is:starred")) == 1);
    CHECK(unreadFor(QStringLiteral("4"), QStringLiteral("-rust")) == 4);
    CHECK(unreadFor(QStringLiteral("5"), QStringLiteral("is:read")) == 0);
    // A name that matches nothing must not widen the search to everything.
    CHECK(unreadFor(QStringLiteral("6"), QStringLiteral("rust feed:missing")) == 0);
    CHECK(unreadFor(QStringLiteral("7"), QStringLiteral("\"'; DROP TABLE article; --")) == 0);
}

TEST_CASE("Card limits are clamped and a write announces itself", "[dashboard]") {
    StorageFixture fixture;
    startEmpty(fixture);
    DashboardService service(fixture.engine(), [] { return noon(); });
    QSignalSpy changed(&service, &DashboardService::changed);
    add(service, DashboardWidgetKind::SmartView, 0, QStringLiteral("all"), 0, 5000);
    CHECK(changed.count() == 1);

    DashboardWidget widget = load(service).cards.first().widget;
    CHECK(widget.columnSpan == 1);
    CHECK(widget.maxItems == storage::kMaxDashboardItems);

    widget.title = QStringLiteral("  Mine  ");
    widget.columnSpan = 9;
    REQUIRE(await(service.update(widget)).isEmpty());
    const DashboardCard card = load(service).cards.first();
    CHECK(card.title == QStringLiteral("Mine"));
    CHECK(card.widget.columnSpan == storage::kMaxDashboardColumnSpan);
}
