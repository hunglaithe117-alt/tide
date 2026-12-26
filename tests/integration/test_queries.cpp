// Golden EXPLAIN QUERY PLAN output for the article queries. Whole plan strings are compared,
// because substring checks miss covering indexes and temp B-trees. The SQL and binds come from
// the same builder the repository uses.
#include <catch2/catch_test_macros.hpp>

#include <QStringList>
#include <QTemporaryDir>

#include <array>
#include <optional>
#include <string>

#include "storage/database.h"
#include "storage/migration_runner.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/ingest.h"
#include "storage/repositories/query_builder.h"
#include "storage/repositories/statement.h"
#include "storage/repositories/tag_repository.h"

using tide::ArticleQuery;
using tide::storage::ArticleRepository;
using tide::storage::buildPageQuery;
using tide::storage::Database;
using tide::storage::PageFilter;
using tide::storage::PreparedQuery;
using tide::storage::VerifiedQuery;

namespace {

struct GoldenPlan {
    VerifiedQuery query;
    const char* plan;  // One EXPLAIN QUERY PLAN detail line, joined with '\n'.
};

// Captured from a real run on Conan's sqlite3/3.55.0. An SQLite formatting change will fail
// visibly.
const std::array<GoldenPlan, 14> kGoldenPlans{{
        {VerifiedQuery::GlobalPage,
                "SEARCH a USING COVERING INDEX idx_article_page_cover (published_at<?)\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH b USING INTEGER PRIMARY KEY (rowid=?)\n"
                "LIST SUBQUERY 2\n"
                "SCAN article USING COVERING INDEX idx_article_has_note\n"
                "CREATE BLOOM FILTER\n"
                "CORRELATED SCALAR SUBQUERY 3\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 4\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::GlobalFirstPage,
                "SCAN a USING COVERING INDEX idx_article_page_cover\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH b USING INTEGER PRIMARY KEY (rowid=?)\n"
                "LIST SUBQUERY 2\n"
                "SCAN article USING COVERING INDEX idx_article_has_note\n"
                "CREATE BLOOM FILTER\n"
                "CORRELATED SCALAR SUBQUERY 3\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 4\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::FeedPage,
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "SEARCH a USING COVERING INDEX idx_article_feed_cover (feed_id=? AND published_at<?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH b USING INTEGER PRIMARY KEY (rowid=?)\n"
                "LIST SUBQUERY 2\n"
                "SCAN article USING COVERING INDEX idx_article_has_note\n"
                "CREATE BLOOM FILTER\n"
                "CORRELATED SCALAR SUBQUERY 3\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 4\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::FolderPage,
                "SEARCH a USING COVERING INDEX idx_article_page_cover (published_at<?)\n"
                "LIST SUBQUERY 8\n"
                "SEARCH feed USING COVERING INDEX idx_feed_folder (folder_id=?)\n"
                "LIST SUBQUERY 7\n"
                "MATERIALIZE tree\n"
                "SETUP\n"
                "SEARCH folder USING INTEGER PRIMARY KEY (rowid=?)\n"
                "RECURSIVE STEP\n"
                "SCAN t\n"
                "SEARCH f USING COVERING INDEX idx_folder_parent (parent_id=?)\n"
                "SCAN tree\n"
                "CREATE BLOOM FILTER\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "CORRELATED SCALAR SUBQUERY 3\n"
                "SEARCH b USING INTEGER PRIMARY KEY (rowid=?)\n"
                "LIST SUBQUERY 4\n"
                "SCAN article USING COVERING INDEX idx_article_has_note\n"
                "CREATE BLOOM FILTER\n"
                "CORRELATED SCALAR SUBQUERY 5\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 6\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::FolderUnreadPage,
                "SEARCH a USING COVERING INDEX idx_article_page_cover (published_at<?)\n"
                "LIST SUBQUERY 8\n"
                "SEARCH feed USING COVERING INDEX idx_feed_folder (folder_id=?)\n"
                "LIST SUBQUERY 7\n"
                "MATERIALIZE tree\n"
                "SETUP\n"
                "SEARCH folder USING INTEGER PRIMARY KEY (rowid=?)\n"
                "RECURSIVE STEP\n"
                "SCAN t\n"
                "SEARCH f USING COVERING INDEX idx_folder_parent (parent_id=?)\n"
                "SCAN tree\n"
                "CREATE BLOOM FILTER\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "CORRELATED SCALAR SUBQUERY 3\n"
                "SEARCH b USING INTEGER PRIMARY KEY (rowid=?)\n"
                "LIST SUBQUERY 4\n"
                "SCAN article USING COVERING INDEX idx_article_has_note\n"
                "CREATE BLOOM FILTER\n"
                "CORRELATED SCALAR SUBQUERY 5\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 6\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::TagPage,
                "SEARCH a USING COVERING INDEX idx_article_page_cover (published_at<?)\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "SEARCH tg EXISTS USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=? AND tag_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH b USING INTEGER PRIMARY KEY (rowid=?)\n"
                "LIST SUBQUERY 2\n"
                "SCAN article USING COVERING INDEX idx_article_has_note\n"
                "CREATE BLOOM FILTER\n"
                "CORRELATED SCALAR SUBQUERY 3\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 4\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::UnreadPage,
                "SEARCH a USING COVERING INDEX idx_article_page_cover (published_at<?)\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH b USING INTEGER PRIMARY KEY (rowid=?)\n"
                "LIST SUBQUERY 2\n"
                "SCAN article USING COVERING INDEX idx_article_has_note\n"
                "CREATE BLOOM FILTER\n"
                "CORRELATED SCALAR SUBQUERY 3\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 4\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::StarredPage,
                "SEARCH a USING COVERING INDEX idx_article_page_cover (published_at<?)\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH b USING INTEGER PRIMARY KEY (rowid=?)\n"
                "LIST SUBQUERY 2\n"
                "SCAN article USING COVERING INDEX idx_article_has_note\n"
                "CREATE BLOOM FILTER\n"
                "CORRELATED SCALAR SUBQUERY 3\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 4\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::FeedStarredPage,
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "SEARCH a USING COVERING INDEX idx_article_feed_cover (feed_id=? AND published_at<?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH b USING INTEGER PRIMARY KEY (rowid=?)\n"
                "LIST SUBQUERY 2\n"
                "SCAN article USING COVERING INDEX idx_article_has_note\n"
                "CREATE BLOOM FILTER\n"
                "CORRELATED SCALAR SUBQUERY 3\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 4\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::UnreadCounts,
                "SCAN article USING COVERING INDEX idx_article_feed_unread"},
        {VerifiedQuery::SearchRelevance,
                "CO-ROUTINE hits\n"
                "MATERIALIZE newest\n"
                "SCAN article_fts VIRTUAL TABLE INDEX 192:M4\n"
                "LIST SUBQUERY 1\n"
                "SCAN article USING COVERING INDEX idx_article_hidden\n"
                "CREATE BLOOM FILTER\n"
                "SCAN newest\n"
                "USE TEMP B-TREE FOR ORDER BY\n"
                "SCAN hits\n"
                "SEARCH a USING INTEGER PRIMARY KEY (rowid=?)\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "CORRELATED SCALAR SUBQUERY 4\n"
                "SEARCH b USING INTEGER PRIMARY KEY (rowid=?)\n"
                "LIST SUBQUERY 5\n"
                "SCAN article USING COVERING INDEX idx_article_has_note\n"
                "CREATE BLOOM FILTER\n"
                "CORRELATED SCALAR SUBQUERY 6\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 7\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 8\n"
                "SCAN article_fts VIRTUAL TABLE INDEX 0:=M4"},
        {VerifiedQuery::SearchDate,
                "CO-ROUTINE hits\n"
                "SCAN article_fts VIRTUAL TABLE INDEX 0:M4\n"
                "LIST SUBQUERY 1\n"
                "SCAN article USING COVERING INDEX idx_article_hidden\n"
                "CREATE BLOOM FILTER\n"
                "SEARCH a USING INTEGER PRIMARY KEY (rowid=?)\n"
                "USE TEMP B-TREE FOR ORDER BY\n"
                "SCAN hits\n"
                "SEARCH a USING INTEGER PRIMARY KEY (rowid=?)\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "CORRELATED SCALAR SUBQUERY 3\n"
                "SEARCH b USING INTEGER PRIMARY KEY (rowid=?)\n"
                "LIST SUBQUERY 4\n"
                "SCAN article USING COVERING INDEX idx_article_has_note\n"
                "CREATE BLOOM FILTER\n"
                "CORRELATED SCALAR SUBQUERY 5\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 6\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 7\n"
                "SCAN article_fts VIRTUAL TABLE INDEX 0:=M4\n"
                "USE TEMP B-TREE FOR ORDER BY"},
        {VerifiedQuery::MarkReadAll,
                "SCAN article USING COVERING INDEX idx_article_unread"},
        {VerifiedQuery::MarkReadFeed,
                "SEARCH article USING COVERING INDEX idx_article_feed_unread (feed_id=?)"},
}};

// Date-ordered keyset pages must be sorted by the index, so a temp B-tree is a failure.
// Search is excluded: FTS5 MATCH results need sorting, which is why they are capped.
const std::array<VerifiedQuery, 9> kOrderedPageQueries{
        VerifiedQuery::GlobalPage,       VerifiedQuery::GlobalFirstPage,
        VerifiedQuery::FeedPage,         VerifiedQuery::FolderPage,
        VerifiedQuery::FolderUnreadPage, VerifiedQuery::TagPage,
        VerifiedQuery::UnreadPage,       VerifiedQuery::StarredPage,
        VerifiedQuery::FeedStarredPage,
};

std::string detail(const std::optional<tide::storage::StorageError>& error) {
    return error.has_value() ? error->message.toStdString() : std::string{"<no error>"};
}

std::optional<Database> openMigrated(const QTemporaryDir& dir) {
    tide::storage::StorageError error;
    auto db = Database::open(dir.filePath(QStringLiteral("tide.db")), &error);
    if (!db.has_value()) {
        INFO(error.message.toStdString());
        return std::nullopt;
    }
    const auto migrated =
            tide::storage::MigrationRunner(tide::storage::defaultMigrations()).run(*db);
    if (migrated.has_value()) {
        INFO(migrated->message.toStdString());
        return std::nullopt;
    }
    return db;
}

QString planOf(Database& db, VerifiedQuery query) {
    PreparedQuery prepared;
    const auto built = ArticleRepository::verifiedQuery(query, &prepared);
    INFO(detail(built));
    REQUIRE(built == std::nullopt);
    QString plan;
    const auto explained = db.explain(prepared.sql, prepared.binds, &plan);
    INFO(detail(explained));
    REQUIRE(explained == std::nullopt);
    return plan;
}

}  // namespace

TEST_CASE("test_queries_plans_match_the_captured_golden_strings", "[queries]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());

    for (const GoldenPlan& golden : kGoldenPlans) {
        const QString actual = planOf(*db, golden.query);
        INFO(tide::storage::verifiedQueryName(golden.query).toStdString());
        // std::string so a mismatch prints both plans instead of "{?}".
        CHECK(actual.toStdString() == std::string{golden.plan});
    }
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_queries_ordered_pages_never_sort_through_a_temp_btree", "[queries]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());

    for (const VerifiedQuery query : kOrderedPageQueries) {
        const QString plan = planOf(*db, query);
        INFO(tide::storage::verifiedQueryName(query).toStdString());
        CHECK(!plan.contains(QStringLiteral("USE TEMP B-TREE FOR ORDER BY")));
    }
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_queries_ordered_pages_read_article_through_an_index", "[queries]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());

    for (const VerifiedQuery query : kOrderedPageQueries) {
        const QString plan = planOf(*db, query);
        INFO(tide::storage::verifiedQueryName(query).toStdString());
        // Every article access must use an index; "SCAN a USING INDEX ..." on a partial index is fine.
        for (const QString& line : plan.split(QLatin1Char('\n'))) {
            const QString trimmed = line.trimmed();
            if (trimmed.contains(QStringLiteral("SCAN a"))) {
                CHECK((trimmed.contains(QStringLiteral("USING INDEX"))
                       || trimmed.contains(QStringLiteral("COVERING INDEX"))));
            }
        }
    }
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_queries_list_projection_never_loads_article_bodies", "[queries]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());

    // List queries must not load the body; content_text appears only in the excerpt fallback.
    const std::array<VerifiedQuery, 11> listQueries{
            VerifiedQuery::GlobalPage,       VerifiedQuery::FeedPage,
            VerifiedQuery::FolderPage,       VerifiedQuery::FolderUnreadPage,
            VerifiedQuery::TagPage,          VerifiedQuery::UnreadPage,
            VerifiedQuery::StarredPage,      VerifiedQuery::FeedStarredPage,
            VerifiedQuery::SearchRelevance,  VerifiedQuery::SearchDate,
            VerifiedQuery::GlobalFirstPage,
    };
    for (const VerifiedQuery query : listQueries) {
        PreparedQuery prepared;
        REQUIRE(ArticleRepository::verifiedQuery(query, &prepared) == std::nullopt);
        INFO(tide::storage::verifiedQueryName(query).toStdString());
        CHECK(!prepared.sql.contains(QStringLiteral("content_html")));
        CHECK(prepared.sql.count(QStringLiteral("content_text")) == 1);
        CHECK(prepared.sql.contains(
                QStringLiteral("CASE WHEN a.summary IS NOT NULL THEN substr(a.summary, 1, 240)")));
    }
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_queries_builder_binds_every_value_and_interpolates_no_text", "[queries]") {
    // User text must arrive as bind values; the SQL stays the builder's own text.
    ArticleQuery query;
    query.scope = tide::Scope::search(QStringLiteral("\"Robert'); DROP TABLE article;--\""));
    query.sort = tide::SortOrder::RelevanceAsc;
    PreparedQuery prepared;
    REQUIRE(buildPageQuery(query, PageFilter{}, &prepared) == std::nullopt);
    CHECK(!prepared.sql.contains(QStringLiteral("DROP TABLE")));
    CHECK(prepared.binds.value(0).toString().contains(QStringLiteral("DROP TABLE")));
}

TEST_CASE("test_queries_reject_collapse_duplicates_including_search_scope", "[queries]") {
    // Duplicate collapsing is done by the article model, not the page query. The rejection must
    // come before the Search branch, or search would silently ignore the flag.
    for (const tide::Scope& scope :
         {tide::Scope::all(), tide::Scope::search(QStringLiteral("tide"))}) {
        ArticleQuery query;
        query.scope = scope;
        query.sort = scope.kind == tide::Scope::Kind::Search ? tide::SortOrder::RelevanceAsc
                                                            : tide::SortOrder::PublishedDesc;
        query.collapseDuplicates = true;
        PreparedQuery prepared;
        const auto failure = buildPageQuery(query, PageFilter{}, &prepared);
        INFO(static_cast<int>(scope.kind));
        REQUIRE(failure.has_value());
        CHECK(failure->message.contains(QStringLiteral("collapseDuplicates")));
    }
}

TEST_CASE("test_queries_covering_projection_and_search_edge_cases", "[queries]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    auto db = openMigrated(dir);
    REQUIRE(db.has_value());

    constexpr qint64 kNow = 1700000000;
    qint64 rootFolderId = 0;
    qint64 childFolderId = 0;
    tide::Folder root;
    root.name = QStringLiteral("Root");
    root.createdAt = kNow;
    REQUIRE(tide::storage::FolderRepository(*db).insert(root, &rootFolderId) == std::nullopt);
    tide::Folder child;
    child.name = QStringLiteral("Child");
    child.parentId = rootFolderId;
    child.createdAt = kNow;
    REQUIRE(tide::storage::FolderRepository(*db).insert(child, &childFolderId) == std::nullopt);

    qint64 feedInFolder = 0;
    qint64 otherFeed = 0;
    for (auto [url, folder, outId] : {
             std::tuple{"https://a.example/rss", std::optional<qint64>(childFolderId), &feedInFolder},
             std::tuple{"https://b.example/rss", std::optional<qint64>(std::nullopt), &otherFeed},
         }) {
        tide::Feed feed;
        feed.url = QString::fromLatin1(url);
        feed.urlKey = feed.url;
        feed.title = feed.url;
        feed.folderId = folder;
        feed.createdAt = kNow;
        feed.updatedAt = kNow;
        REQUIRE(tide::storage::FeedRepository(*db).insert(feed, outId) == std::nullopt);
    }

    qint64 tagId = 0;
    REQUIRE(tide::storage::TagRepository(*db).insert(QStringLiteral("Alpha"), {}, &tagId)
            == std::nullopt);

    tide::storage::IngestRequest req1;
    req1.feedId = feedInFolder;
    req1.fetchedAt = kNow;
    for (int i = 0; i < 4; ++i) {
        tide::storage::IngestArticle item;
        item.guid = QStringLiteral("f1-%1").arg(i);
        item.title = QStringLiteral("Signal %1").arg(i);
        item.contentText = QStringLiteral("tide body %1").arg(i);
        item.hash = QStringLiteral("h1-%1").arg(i);
        item.publishedAt = kNow - i * 10;
        if (i == 0) item.summary = QStringLiteral("Custom summary 0");
        if (i == 1) item.summary = QString();  // NULL when bound via bindNullIfEmpty
        req1.items.append(item);
    }
    tide::IngestDelta d1;
    REQUIRE(tide::storage::IngestTransaction(*db).ingest(req1, &d1) == std::nullopt);
    REQUIRE(d1.insertedIds.size() == 4);

    // Force an explicit empty-string (non-NULL) summary on item 2.
    {
        tide::storage::Statement stmt(*db, "UPDATE article SET summary = '' WHERE id = ?1", "empty summary");
        REQUIRE(stmt.failure() == std::nullopt);
        REQUIRE(stmt.bind(1, d1.insertedIds.at(2)) == std::nullopt);
        bool row = false;
        REQUIRE(stmt.step(&row) == std::nullopt);
    }

    ArticleRepository repo(*db);
    // Attach note to item 0, empty note to item 1, NULL note stays on items 2 & 3.
    REQUIRE(repo.setNote(d1.insertedIds.at(0), QStringLiteral("Keep this")) == std::nullopt);
    REQUIRE(repo.setNote(d1.insertedIds.at(1), QStringLiteral("")) == std::nullopt);
    // Hide item 3, mark item 2 read, tag item 0 & 3.
    REQUIRE(repo.setHidden(d1.insertedIds.at(3), true) == std::nullopt);
    REQUIRE(repo.setRead(d1.insertedIds.at(2), true, kNow) == std::nullopt);
    REQUIRE(tide::storage::TagRepository(*db).attach(d1.insertedIds.at(0), tagId) == std::nullopt);
    REQUIRE(tide::storage::TagRepository(*db).attach(d1.insertedIds.at(3), tagId) == std::nullopt);

    // Add a non-folder article with the same search term.
    tide::storage::IngestRequest req2;
    req2.feedId = otherFeed;
    req2.fetchedAt = kNow;
    tide::storage::IngestArticle other;
    other.guid = QStringLiteral("f2-0");
    other.title = QStringLiteral("Other signal");
    other.contentText = QStringLiteral("tide body other");
    other.summary = QStringLiteral("Other summary");
    other.hash = QStringLiteral("h2-0");
    other.publishedAt = kNow + 10;
    req2.items.append(other);
    tide::IngestDelta d2;
    REQUIRE(tide::storage::IngestTransaction(*db).ingest(req2, &d2) == std::nullopt);

    // Check covering projection semantics: summary, NULL summary fallback, '' summary, has_note.
    ArticleQuery folderQ;
    folderQ.scope = tide::Scope::folder(rootFolderId, true);
    QVector<tide::ArticleListItem> folderRows;
    REQUIRE(repo.page(folderQ, {}, &folderRows) == std::nullopt);
    REQUIRE(folderRows.size() == 3);  // hidden item 3 excluded
    CHECK(folderRows.at(0).excerpt == QStringLiteral("Custom summary 0"));
    CHECK(folderRows.at(0).hasNote);
    CHECK(folderRows.at(1).excerpt == QStringLiteral("tide body 1"));
    CHECK_FALSE(folderRows.at(1).hasNote);
    CHECK(folderRows.at(2).excerpt.isEmpty());
    CHECK_FALSE(folderRows.at(2).hasNote);

    // SearchRelevance excludes hidden rows and paginates with cursor cleanly.
    QVector<qint64> pagedIds;
    ArticleQuery relQ;
    relQ.scope = tide::Scope::search(QStringLiteral("\"tide\""));
    relQ.sort = tide::SortOrder::RelevanceAsc;
    relQ.limit = 2;
    while (true) {
        QVector<tide::ArticleListItem> chunk;
        REQUIRE(repo.page(relQ, {}, &chunk) == std::nullopt);
        for (const auto& item : chunk) pagedIds.append(item.id);
        if (chunk.size() < relQ.limit) break;
        relQ.cursor = tide::KeysetCursor::forRank(chunk.last().searchRank, chunk.last().id);
    }
    CHECK(pagedIds.size() == 4);
    CHECK_FALSE(pagedIds.contains(d1.insertedIds.at(3)));

    // SearchDate also excludes hidden rows.
    ArticleQuery dateQ;
    dateQ.scope = tide::Scope::search(QStringLiteral("\"tide\""));
    dateQ.sort = tide::SortOrder::PublishedDesc;
    QVector<tide::ArticleListItem> dateRows;
    REQUIRE(repo.page(dateQ, {}, &dateRows) == std::nullopt);
    CHECK(dateRows.size() == 4);

    // Search + unreadOnly + within=Folder (recursive).
    PageFilter folderUnread;
    folderUnread.unreadOnly = true;
    folderUnread.within = tide::Scope::folder(rootFolderId, true);
    QVector<tide::ArticleListItem> fuRows;
    REQUIRE(repo.page(dateQ, folderUnread, &fuRows) == std::nullopt);
    CHECK(fuRows.size() == 2);  // items 0 and 1 (2 is read, 3 is hidden)

    // Search + unreadOnly + within=Tag.
    PageFilter tagUnread;
    tagUnread.unreadOnly = true;
    tagUnread.within = tide::Scope::tag(tagId);
    QVector<tide::ArticleListItem> tuRows;
    REQUIRE(repo.page(dateQ, tagUnread, &tuRows) == std::nullopt);
    REQUIRE(tuRows.size() == 1);
    CHECK(tuRows.at(0).id == d1.insertedIds.at(0));

    // Feed scope uses idx_article_feed_cover and excludes hidden rows.
    ArticleQuery feedQ;
    feedQ.scope = tide::Scope::feed(feedInFolder);
    QVector<tide::ArticleListItem> feedRows;
    REQUIRE(repo.page(feedQ, {}, &feedRows) == std::nullopt);
    CHECK(feedRows.size() == 3);
    CHECK(feedRows.at(0).hasNote);

    CHECK(db->close() == std::nullopt);
}
