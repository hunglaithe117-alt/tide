// Duplicate grouping: the lookup's query plan (T6.5 d), ten collapsed pages (e), and what reading
// one copy does to the others.
#include <catch2/catch_test_macros.hpp>

#include <QSet>
#include <QSignalSpy>

#include "integration/area_helpers.h"
#include "services/article_actions.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/query_builder.h"

namespace tide {
namespace {

using services::ArticleActions;
using test::scalar;

constexpr qint64 kHour = 3600;
constexpr qint64 kBase = 1'798'000'000;

struct Library {
    test::StorageFixture storage;
    QVector<qint64> feeds;

    Library() {
        for (const char* name : {"a", "b", "c"}) {
            feeds.append(storage.addFeed(test::feedNamed(QString::fromLatin1(name))));
        }
    }
    qint64 add(int feed, int story, qint64 at) {
        storage::IngestArticle article =
            test::article(QStringLiteral("s%1f%2").arg(story).arg(feed), QStringLiteral("t"));
        article.hash = QStringLiteral("story%1").arg(story);
        article.publishedAt = at;
        return test::addArticle(storage, feeds.at(feed), article);
    }
    bool isRead(qint64 id) {
        return scalar(storage,
                      QStringLiteral("SELECT is_read FROM article WHERE id=%1").arg(id)) ==
               QStringLiteral("1");
    }
    void set(const char* key, const QVariant& value) {
        REQUIRE(storage.settings().set(QString::fromLatin1(key), value));
    }
};

}  // namespace

TEST_CASE("The duplicate lookup reads articles through the hash index", "[duplicates]") {
    Library library;
    for (int story = 0; story < 300; ++story) {
        for (int feed = 0; feed < 3; ++feed) library.add(feed, story, kBase + story * kHour);
    }
    test::execute(library.storage, QStringLiteral("ANALYZE"));

    const auto planOf = [&](const storage::PreparedQuery& query) {
        return library.storage.run([&](storage::StorageContext& context) {
            QString plan;
            test::StorageFixture::check(context.db.explain(query.sql, query.binds, &plan));
            return plan;
        });
    };
    const auto check = [&](const storage::PreparedQuery& query) {
        const QString plan = planOf(query);
        INFO(plan.toStdString());
        CHECK(plan.contains(QStringLiteral("idx_article_hash_time")));
        for (const QString& line : plan.split(u'\n')) {  // "a" is the article table.
            CHECK_FALSE((line.trimmed() + u' ').startsWith(QStringLiteral("SCAN a ")));
        }
    };

    storage::PreparedQuery verified;
    REQUIRE_FALSE(storage::ArticleRepository::verifiedQuery(storage::VerifiedQuery::DuplicateLookup,
                                                            &verified));
    check(verified);

    // The scopes whose lists collapse duplicates, each asking for the copies of a page of stories.
    QStringList hashes;
    for (int story = 0; story < 50; ++story) hashes.append(QStringLiteral("story%1").arg(story));
    for (const Scope& scope : {Scope::all(), Scope::unread(), Scope::starred(),
                               Scope::feed(library.feeds.at(0))}) {
        INFO(static_cast<int>(scope.kind));
        ArticleQuery query;
        query.scope = scope;
        query.limit = 50;
        storage::PageFilter filter;
        filter.hashes = hashes;
        storage::PreparedQuery built;
        REQUIRE_FALSE(storage::buildPageQuery(query, filter, &built));
        check(built);
    }
}

TEST_CASE("Ten and more collapsed pages never repeat a story", "[duplicates]") {
    Library library;
    constexpr int kStories = 25;
    QSet<qint64> primaries;
    for (int story = 0; story < kStories; ++story) {
        const qint64 at = kBase + story * kHour;
        primaries.insert(library.add(0, story, at));
        library.add(1, story, at + 30 * 60);
        library.add(2, story, at + 90 * 60);  // Sorts after the next story's first copy.
    }

    ArticleQuery query;
    query.collapseDuplicates = true;
    query.limit = 2;
    QVector<qint64> seen;
    int pages = 0;
    while (true) {
        const auto items = library.storage.run([&](storage::StorageContext& context) {
            QVector<ArticleListItem> page;
            test::StorageFixture::check(
                storage::ArticleRepository(context.db).page(query, {}, 72, &page));
            return page;
        });
        if (items.isEmpty()) break;
        ++pages;
        for (const ArticleListItem& item : items) seen.append(item.id);
        query.cursor = KeysetCursor::forDate(items.last().publishedAt, items.last().id);
        REQUIRE(pages <= kStories);
    }
    CHECK(pages >= 10);
    CHECK(seen.size() == kStories);
    CHECK(QSet<qint64>(seen.begin(), seen.end()) == primaries);
}

TEST_CASE("Reading a collapsed story marks its copies only when asked to", "[duplicates]") {
    Library library;
    ArticleActions actions(library.storage.engine(), library.storage.settings());
    QSignalSpy read(&actions, &ArticleActions::readStateChanged);
    int story = 0;

    // A fresh story of three copies, read through its primary the way opening it does.
    const auto readPrimary = [&](bool opened) {
        ++story;
        QVector<qint64> ids;
        for (int feed = 0; feed < 3; ++feed) {
            ids.append(library.add(feed, story, kBase + story * kHour + feed));
        }
        const qsizetype before = read.size();
        if (opened) {
            actions.markOpened(ids.first());
        } else {
            actions.markRead({ids.first()});
        }
        REQUIRE(test::waitFor([&] { return read.size() > before; }, 5'000 * test::kTimeScale));
        return ids;
    };

    for (const bool opened : {true, false}) {
        INFO(opened);
        library.set("reading.collapse_duplicates", true);
        library.set("reading.mark_duplicates_read", false);
        QVector<qint64> ids = readPrimary(opened);
        CHECK(library.isRead(ids[0]));
        CHECK_FALSE(library.isRead(ids[1]));
        CHECK_FALSE(library.isRead(ids[2]));

        library.set("reading.mark_duplicates_read", true);
        ids = readPrimary(opened);
        for (const qint64 id : ids) CHECK(library.isRead(id));

        // With collapsing off the copies are separate rows and stay unread.
        library.set("reading.collapse_duplicates", false);
        ids = readPrimary(opened);
        CHECK(library.isRead(ids[0]));
        CHECK_FALSE(library.isRead(ids[1]));
        CHECK_FALSE(library.isRead(ids[2]));
    }

    library.set("reading.collapse_duplicates", true);
    const QVector<qint64> ids = readPrimary(false);
    REQUIRE(actions.canUndo());
    actions.undo();
    REQUIRE(test::waitFor([&] { return !library.isRead(ids[0]); }, 5'000 * test::kTimeScale));
    for (const qint64 id : ids) CHECK_FALSE(library.isRead(id));
}

}  // namespace tide
