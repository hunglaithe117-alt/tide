// Duplicate grouping: the pure rule and the collapsed article page built on it.
#include <catch2/catch_test_macros.hpp>

#include <QSet>

#include "integration/area_helpers.h"
#include "storage/repositories/article_list_repository.h"

namespace tide {
namespace {

using storage::DuplicateGroups;
using storage::DuplicateKey;
using storage::groupDuplicates;

constexpr qint64 kHour = 3600;
constexpr qint64 kBase = 1'798'000'000;
constexpr qint64 kWindow = 72 * kHour;

DuplicateKey key(qint64 id, qint64 feed, qint64 at, const char* hash = "h") {
    return DuplicateKey{id, feed, QString::fromLatin1(hash), at};
}

}  // namespace

TEST_CASE("Copies from several feeds group under the oldest one", "[duplicates]") {
    const DuplicateGroups groups = groupDuplicates(
        {key(3, 3, kBase + 20), key(1, 1, kBase + 10), key(2, 2, kBase),
         key(4, 4, kBase, "other"), key(5, 5, kBase, "")},
        kWindow);
    CHECK(groups.primaryOf.value(1) == 2);
    CHECK(groups.primaryOf.value(2) == 2);
    CHECK(groups.primaryOf.value(3) == 2);
    CHECK(groups.count.value(2) == 2);
    CHECK(groups.count.size() == 1);
    CHECK_FALSE(groups.primaryOf.contains(4));
    CHECK_FALSE(groups.primaryOf.contains(5));
    CHECK(groupDuplicates({}, kWindow).primaryOf.isEmpty());
}

TEST_CASE("The duplicate window is inclusive and measured from the primary", "[duplicates]") {
    const DuplicateGroups edge =
        groupDuplicates({key(1, 1, kBase), key(2, 2, kBase + kWindow)}, kWindow);
    CHECK(edge.count.value(1) == 1);
    const DuplicateGroups past =
        groupDuplicates({key(1, 1, kBase), key(2, 2, kBase + kWindow + 1)}, kWindow);
    CHECK(past.primaryOf.isEmpty());

    // A chain of copies does not stretch the window; the later ones form their own group.
    const DuplicateGroups chain = groupDuplicates(
        {key(1, 1, kBase), key(2, 2, kBase + 50 * kHour), key(3, 3, kBase + 100 * kHour),
         key(4, 4, kBase + 110 * kHour)},
        kWindow);
    CHECK(chain.primaryOf.value(2) == 1);
    CHECK(chain.primaryOf.value(3) == 3);
    CHECK(chain.primaryOf.value(4) == 3);
}

TEST_CASE("Ties go to the lowest feed id, and one feed alone never groups", "[duplicates]") {
    const DuplicateGroups tie = groupDuplicates({key(1, 9, kBase), key(2, 2, kBase)}, kWindow);
    CHECK(tie.primaryOf.value(1) == 2);

    const DuplicateGroups same =
        groupDuplicates({key(1, 1, kBase), key(2, 1, kBase + 10)}, kWindow);
    CHECK(same.primaryOf.isEmpty());

}

TEST_CASE("Five copies across three feeds become one story with four others", "[duplicates]") {
    const DuplicateGroups groups = groupDuplicates(
        {key(1, 1, kBase), key(2, 1, kBase + 10), key(3, 2, kBase + 20), key(4, 2, kBase + 30),
         key(5, 3, kBase + 40)},
        kWindow);
    CHECK(groups.count.value(1) == 4);
    for (qint64 id = 1; id <= 5; ++id) {
        CHECK(groups.primaryOf.value(id) == 1);
    }
}

TEST_CASE("A collapsed article page shows each story once across page boundaries",
          "[duplicates]") {
    test::StorageFixture fixture;
    QVector<qint64> feeds;
    for (const char* name : {"a", "b", "c"}) {
        feeds.append(fixture.addFeed(test::feedNamed(QString::fromLatin1(name))));
    }
    const auto add = [&](int feed, int story, qint64 at) {
        storage::IngestArticle article =
            test::article(QStringLiteral("s%1f%2").arg(story).arg(feed), QStringLiteral("t"));
        article.hash = QStringLiteral("story%1").arg(story);
        article.publishedAt = at;
        return test::addArticle(fixture, feeds.at(feed), article);
    };
    QSet<qint64> primaries;
    for (int story = 0; story < 7; ++story) {
        const qint64 at = kBase + story * kHour;
        primaries.insert(add(0, story, at));
        add(1, story, at + 30 * 60);
        add(2, story, at + 90 * 60);  // Sorts after the next story's first copy.
    }

    const auto page = [&](const ArticleQuery& query, int windowHours) {
        return fixture.run([&](storage::StorageContext& context) {
            QVector<ArticleListItem> items;
            test::StorageFixture::check(storage::ArticleRepository(context.db)
                                            .page(query, {}, windowHours, &items));
            return items;
        });
    };
    for (const SortOrder sort : {SortOrder::PublishedDesc, SortOrder::PublishedAsc}) {
        ArticleQuery query;
        query.collapseDuplicates = true;
        query.sort = sort;
        query.limit = 2;
        QVector<qint64> seen;
        while (true) {
            const QVector<ArticleListItem> items = page(query, 72);
            if (items.isEmpty()) break;
            for (const ArticleListItem& item : items) {
                CHECK(item.duplicateCount == 2);
                seen.append(item.id);
            }
            query.cursor = KeysetCursor::forDate(items.last().publishedAt, items.last().id);
            REQUIRE(seen.size() <= 7);
        }
        CHECK(seen.size() == 7);
        CHECK(QSet<qint64>(seen.begin(), seen.end()) == primaries);
    }

    ArticleQuery flat;
    flat.limit = 50;
    CHECK(page(flat, 72).size() == 21);
    flat.collapseDuplicates = true;
    CHECK(page(flat, 0).size() == 21);  // No window, only exact same moments would group.
}

}  // namespace tide
