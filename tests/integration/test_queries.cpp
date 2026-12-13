// 02 §5 — the verified EXPLAIN QUERY PLAN set (T1.5 corrections 1 and 2).
//
// Each query's plan is pinned as one golden string captured from a real run against Conan's
// sqlite 3.55, not assembled from substring checks: "SEARCH a" vs "SEARCH article", a covering
// variant, or a trailing USE TEMP B-TREE FOR ORDER BY all have to be visible, and each of those
// slips past a `contains("USING INDEX x")` assertion.
//
// The statement and its binds come from the same builder the repository executes, so the plan
// pinned here is the plan production gets.
#include <catch2/catch_test_macros.hpp>

#include <QStringList>
#include <QTemporaryDir>

#include <array>
#include <optional>
#include <string>

#include "storage/database.h"
#include "storage/migration_runner.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/query_builder.h"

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

// Captured from ArticleRepository::verifiedQuery + Database::explain on sqlite 3.55.0 (Conan's
// sqlite3/3.55.0). Binds are representative values; EXPLAIN QUERY PLAN compiles without reading
// a row. The captures are the plan rows' `detail` text, so a change in SQLite's own formatting
// is a visible failure rather than a silently matching substring.
const std::array<GoldenPlan, 14> kGoldenPlans{{
        {VerifiedQuery::GlobalPage,
                "SEARCH a USING INDEX idx_article_page (published_at<?)\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 2\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::GlobalFirstPage,
                "SCAN a USING INDEX idx_article_page\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 2\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::FeedPage,
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "SEARCH a USING INDEX idx_article_feed_time (feed_id=? AND published_at<?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 2\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::FolderPage,
                "SEARCH a USING INDEX idx_article_page (published_at<?)\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "LIST SUBQUERY 5\n"
                "MATERIALIZE tree\n"
                "SETUP\n"
                "SEARCH folder USING INTEGER PRIMARY KEY (rowid=?)\n"
                "RECURSIVE STEP\n"
                "SCAN t\n"
                "SEARCH f USING COVERING INDEX idx_folder_parent (parent_id=?)\n"
                "SCAN tree\n"
                "CREATE BLOOM FILTER\n"
                "CORRELATED SCALAR SUBQUERY 3\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 4\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::FolderUnreadPage,
                "SEARCH a USING INDEX idx_article_page (published_at<?)\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "LIST SUBQUERY 5\n"
                "MATERIALIZE tree\n"
                "SETUP\n"
                "SEARCH folder USING INTEGER PRIMARY KEY (rowid=?)\n"
                "RECURSIVE STEP\n"
                "SCAN t\n"
                "SEARCH f USING COVERING INDEX idx_folder_parent (parent_id=?)\n"
                "SCAN tree\n"
                "CREATE BLOOM FILTER\n"
                "CORRELATED SCALAR SUBQUERY 3\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 4\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::TagPage,
                "SEARCH a USING INDEX idx_article_page (published_at<?)\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "SEARCH tg EXISTS USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=? AND tag_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 2\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::UnreadPage,
                "SEARCH a USING INDEX idx_article_unread (published_at<?)\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 2\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::StarredPage,
                "SEARCH a USING INDEX idx_article_starred (published_at<?)\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 2\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::FeedStarredPage,
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "SEARCH a USING INDEX idx_article_feed_time (feed_id=? AND published_at<?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 2\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)"},
        {VerifiedQuery::UnreadCounts,
                "SCAN article USING COVERING INDEX idx_article_feed_unread"},
        {VerifiedQuery::SearchRelevance,
                "SCAN article_fts VIRTUAL TABLE INDEX 0:M4\n"
                "SEARCH a USING INTEGER PRIMARY KEY (rowid=?)\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 2\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)\n"
                "USE TEMP B-TREE FOR ORDER BY"},
        {VerifiedQuery::SearchDate,
                "SCAN article_fts VIRTUAL TABLE INDEX 0:M4\n"
                "SEARCH a USING INTEGER PRIMARY KEY (rowid=?)\n"
                "SEARCH f USING INTEGER PRIMARY KEY (rowid=?)\n"
                "CORRELATED SCALAR SUBQUERY 1\n"
                "SEARCH e USING COVERING INDEX idx_enclosure_article (article_id=?)\n"
                "CORRELATED SCALAR SUBQUERY 2\n"
                "SEARCH tg USING COVERING INDEX sqlite_autoindex_article_tag_1 (article_id=?)\n"
                "USE TEMP B-TREE FOR ORDER BY"},
        {VerifiedQuery::MarkReadAll,
                "SCAN article USING COVERING INDEX idx_article_unread"},
        {VerifiedQuery::MarkReadFeed,
                "SEARCH article USING COVERING INDEX idx_article_feed_unread (feed_id=?)"},
}};

// The date-ordered keyset pages: 02 §5.1 promises their ORDER BY is satisfied by the index, so
// a temp B-tree here is a failure, not a detail. The two search plans are pinned above but
// excluded here: an FTS5 MATCH result set arrives in rowid order and has to be sorted, which
// is why 02 §5.3 bounds it (2,000 results) instead of promising ordered streaming.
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
        // 02 §5 — no plan may open with a bare scan of the article table. Every article access
        // names an index (including the partial-index "SCAN a USING INDEX idx_article_unread"
        // shape that an ordered partial-index read legitimately produces).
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

    // 02 §1.1 — a list row is the projection, never the body. content_text survives only inside
    // the excerpt fallback the spec's own SQL mandates, and content_html belongs to detail.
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
        CHECK(prepared.sql.contains(QStringLiteral("substr(COALESCE(a.summary, a.content_text,")));
    }
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_queries_builder_binds_every_value_and_interpolates_no_text", "[queries]") {
    // A search expression with quotes and a feed titled like SQL must arrive as bind values, and
    // the statement must still be the builder's own text.
    ArticleQuery query;
    query.scope = tide::Scope::search(QStringLiteral("\"Robert'); DROP TABLE article;--\""));
    query.sort = tide::SortOrder::RelevanceAsc;
    PreparedQuery prepared;
    REQUIRE(buildPageQuery(query, PageFilter{}, &prepared) == std::nullopt);
    CHECK(!prepared.sql.contains(QStringLiteral("DROP TABLE")));
    CHECK(prepared.binds.value(0).toString().contains(QStringLiteral("DROP TABLE")));
}

TEST_CASE("test_queries_reject_collapse_duplicates_including_search_scope", "[queries]") {
    // 05 §3.2 — duplicate collapse is the article model's window function, not a page query.
    // The rejection has to come before the Search branch: a search page that silently ignored
    // the flag would show the duplicates the user asked to hide.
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
