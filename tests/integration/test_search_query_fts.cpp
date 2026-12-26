// Runs parsed queries against the real article_fts table. The unit tests check the expression
// text; only SQLite can say whether it is valid FTS5.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <QRandomGenerator>
#include <QSet>
#include <QTemporaryDir>

#include <optional>

#include "integration/area_helpers.h"
#include "core/search_query.h"
#include "core/types.h"
#include "storage/database.h"
#include "storage/migration_runner.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/ingest.h"
#include "storage/repositories/query_builder.h"
#include "storage/repositories/statement.h"

using tide::core::parseSearchQuery;
using tide::core::SearchParseContext;
using tide::core::SearchQuery;
using tide::storage::Database;
using tide::storage::StorageError;

namespace {

constexpr qint64 kNow = 1700000000;

class SearchFixture {
public:
    SearchFixture() {
        StorageError error;
        db = Database::open(dir.filePath(QStringLiteral("tide.db")), &error);
        REQUIRE(db.has_value());
        REQUIRE(tide::storage::MigrationRunner(tide::storage::defaultMigrations()).run(*db) ==
                std::nullopt);

        tide::Feed feed;
        feed.url = QStringLiteral("https://example.test/feed");
        feed.urlKey = feed.url;
        feed.title = QStringLiteral("Feed");
        feed.createdAt = kNow;
        feed.updatedAt = kNow;
        qint64 feedId = 0;
        REQUIRE(tide::storage::FeedRepository(*db).insert(feed, &feedId) == std::nullopt);

        tide::storage::IngestRequest request;
        request.feedId = feedId;
        request.fetchedAt = kNow;
        for (const char* text : {"Modern C++ in practice", "Crypto prices and C++ draft",
                                 "foo bar baz", "foo then bar", "Tiếng Việt đọc báo"}) {
            tide::storage::IngestArticle item;
            item.title = QString::fromUtf8(text);
            item.guid = item.title;
            item.contentText = item.title;
            item.hash = item.title;
            item.publishedAt = kNow - request.items.size();
            request.items.append(item);
        }
        tide::IngestDelta delta;
        REQUIRE(tide::storage::IngestTransaction(*db).ingest(request, &delta) == std::nullopt);
        REQUIRE(delta.insertedIds.size() == 5);
    }

    std::optional<StorageError> search(const QString& expression, QStringList* titles) {
        tide::ArticleQuery query;
        query.scope = tide::Scope::search(expression);
        query.sort = tide::SortOrder::RelevanceAsc;
        QVector<tide::ArticleListItem> rows;
        const auto failure =
            tide::storage::ArticleRepository(*db).page(query, tide::storage::PageFilter{}, &rows);
        for (const auto& row : rows) titles->append(row.title);
        return failure;
    }

    // The statement shape pure negation is meant for.
    std::optional<StorageError> searchExcluding(const QString& expression, QStringList* titles) {
        tide::storage::Statement statement(
            *db,
            "SELECT a.title FROM article a WHERE a.id NOT IN "
            "(SELECT rowid FROM article_fts WHERE article_fts MATCH ?1) ORDER BY a.id",
            "exclude");
        if (statement.failure().has_value()) return statement.failure();
        if (auto failure = statement.bind(1, expression)) return failure;
        for (bool row = true; row;) {
            if (auto failure = statement.step(&row)) return failure;
            if (row) titles->append(statement.text(0));
        }
        return std::nullopt;
    }

    // Runs whichever statements the parsed query calls for; returns the first error text.
    std::string firstError(const SearchQuery& query) {
        QStringList titles;
        if (!query.matchExpression.isEmpty()) {
            if (const auto failure = search(query.matchExpression, &titles)) {
                return failure->message.toStdString();
            }
        }
        if (!query.excludedTerms.isEmpty()) {
            if (const auto failure = searchExcluding(query.excludedMatch(), &titles)) {
                return failure->message.toStdString();
            }
        }
        return {};
    }

    QTemporaryDir dir;
    std::optional<Database> db;
};

SearchQuery parse(const QString& input) {
    SearchParseContext context;
    context.now = kNow;
    return parseSearchQuery(input, context);
}

}  // namespace

TEST_CASE("test_search_query_fts_returns_the_expected_rows", "[search_query_fts]") {
    SearchFixture fixture;
    const auto titles = [&fixture](const char* input) {
        QStringList found;
        const SearchQuery query = parse(QString::fromUtf8(input));
        const auto failure = fixture.search(query.matchExpression, &found);
        INFO((failure ? failure->message : QString()).toStdString());
        CHECK(failure == std::nullopt);
        found.sort();
        return found.join(u'|').toStdString();
    };
    CHECK(titles("C++ -crypto") == "Modern C++ in practice");
    CHECK(titles("\"foo bar\"") == "foo bar baz");
    CHECK(titles("foo bar") == "foo bar baz|foo then bar");
    CHECK(titles("foo -baz -then") == "");
    CHECK(titles("foo *** -then") == "foo bar baz");
    CHECK(titles("tieng viet") == "Tiếng Việt đọc báo");
}

TEST_CASE("test_search_query_fts_pure_negation", "[search_query_fts]") {
    SearchFixture fixture;
    const SearchQuery query = parse(QStringLiteral("-crypto -foo"));
    REQUIRE(query.matchExpression.isEmpty());
    QStringList titles;
    CHECK(fixture.searchExcluding(query.excludedMatch(), &titles) == std::nullopt);
    CHECK(titles.join(u'|').toStdString() == "Modern C++ in practice|Tiếng Việt đọc báo");
}

TEST_CASE("test_search_query_fts_reports_errors_for_unquoted_input", "[search_query_fts]") {
    // Guards the tests below: a broken expression does surface as an error here.
    SearchFixture fixture;
    QStringList titles;
    CHECK(fixture.search(QStringLiteral("a OR"), &titles).has_value());
    CHECK(fixture.searchExcluding(QStringLiteral("\"unbalanced"), &titles).has_value());
}

TEST_CASE("test_search_query_fts_pathological_input", "[search_query_fts]") {
    SearchFixture fixture;
    for (const char* input : {"\"",       "*",        "NEAR(",      "a OR",
                              "OR",       "NOT",      "-",          "- -a",
                              "a AND",    "(",        ")",          "a:b",
                              "^a",       "a*",       "{title}: x", "'; DROP TABLE article;--",
                              "\"a\" \"", "\"\"\"\"", "a\"b\"c",    "-\"",
                              "-\"a",     "a + b",    "title : a",  "NEAR(a b, 5)",
                              "%s ? ?1",  "\\",       "a\\\"b",     "😀",
                              "-😀 a",    "\u0301a"}) {
        INFO(input);
        CHECK(fixture.firstError(parse(QString::fromUtf8(input))) == "");
    }
    QStringList rows;
    CHECK(fixture.search(QStringLiteral("\"foo\""), &rows) == std::nullopt);
    CHECK(rows.size() == 2);

    // As many terms as the parser lets through, on both sides.
    QString many;
    for (int i = 0; i < 1000; ++i) many += QStringLiteral("w%1 -x%1 ").arg(i);
    CHECK(fixture.firstError(parse(many)) == "");
    many.clear();
    for (int i = 0; i < 1000; ++i) many += QStringLiteral("-x%1 ").arg(i);
    CHECK(fixture.firstError(parse(many)) == "");
    CHECK(fixture.firstError(parse(QString(100000, u'"'))) == "");
}

TEST_CASE("test_search_query_fts_random_input_never_errors", "[search_query_fts]") {
    SearchFixture fixture;
    QRandomGenerator random(42);
    static const QString kSyntax = QStringLiteral("\"\"\"-- **()^:+{},;'\\ \t\n.aAbNOTRE1");
    for (int round = 0; round < 10000; ++round) {
        QString input;
        const int length = random.bounded(0, 40);
        for (int i = 0; i < length; ++i) {
            // Mostly syntax characters, plus any UTF-16 unit including NUL and lone surrogates.
            input += random.bounded(4) == 0
                         ? QChar(static_cast<char16_t>(random.bounded(0x10000)))
                         : kSyntax.at(random.bounded(static_cast<int>(kSyntax.size())));
        }
        const SearchQuery query = parse(input);
        const std::string error = fixture.firstError(query);
        if (!error.empty()) {
            CAPTURE(input.toStdString(), query.matchExpression.toStdString());
            CHECK(error == "");
            break;
        }
    }
}

TEST_CASE("Relevance is judged among the newest matches when a word is everywhere",
          "[search_query_fts]") {
    SearchFixture fixture;
    qint64 feedId = 0;
    {
        tide::storage::Statement statement(*fixture.db, "SELECT id FROM feed", "feed id");
        bool row = false;
        REQUIRE(statement.step(&row) == std::nullopt);
        feedId = statement.integer64(0);
    }

    // The oldest post is by far the best match for the word; kRankedMatches newer ones follow.
    tide::storage::IngestRequest request;
    request.feedId = feedId;
    request.fetchedAt = kNow;
    for (int i = 0; i <= tide::storage::kRankedMatches; ++i) {
        tide::storage::IngestArticle item;
        item.title = i == 0 ? QStringLiteral("zebra zebra zebra zebra")
                            : QStringLiteral("a long report that mentions a zebra once %1").arg(i);
        item.guid = QStringLiteral("zebra-%1").arg(i);
        item.contentText = item.title;
        item.hash = item.guid;
        item.publishedAt = kNow + i;
        request.items.append(item);
    }
    tide::IngestDelta delta;
    REQUIRE(tide::storage::IngestTransaction(*fixture.db).ingest(request, &delta) == std::nullopt);

    tide::ArticleQuery query;
    query.scope = tide::Scope::search(QStringLiteral("\"zebra\""));
    query.sort = tide::SortOrder::RelevanceAsc;
    query.limit = tide::storage::kMaxPageLimit;
    tide::storage::ArticleRepository repository(*fixture.db);
    QSet<QString> seen;
    int rows = 0;
    for (;;) {
        QVector<tide::ArticleListItem> page;
        REQUIRE(repository.page(query, tide::storage::PageFilter{}, &page) == std::nullopt);
        if (page.isEmpty()) break;
        for (const auto& row : page) seen.insert(row.title);
        rows += static_cast<int>(page.size());
        query.cursor = tide::KeysetCursor::forRank(page.last().searchRank, page.last().id);
        REQUIRE(rows <= tide::storage::kRankedMatches);
    }
    CHECK(rows == tide::storage::kRankedMatches);
    CHECK(seen.size() == rows);
    CHECK_FALSE(seen.contains(QStringLiteral("zebra zebra zebra zebra")));

    // Sorted by date, nothing is left out.
    query.cursor.reset();
    query.sort = tide::SortOrder::PublishedAsc;
    QVector<tide::ArticleListItem> oldest;
    REQUIRE(repository.page(query, tide::storage::PageFilter{}, &oldest) == std::nullopt);
    REQUIRE_FALSE(oldest.isEmpty());
    CHECK(oldest.first().title == QStringLiteral("zebra zebra zebra zebra"));
}

TEST_CASE("The search ranking orders rows as bm25 does", "[search_query_fts]") {
    tide::test::StorageFixture storage;
    const qint64 feed = storage.addFeed(tide::test::feedNamed(QStringLiteral("f")));
    // Different lengths, frequencies and columns, so that the scores differ.
    const QStringList bodies{
        QStringLiteral("market update"), QStringLiteral("market market update today"),
        QStringLiteral("nothing about it"), QStringLiteral("the market update was a market update"),
        QStringLiteral("update on the market, a long report that goes on and on and on"),
        QStringLiteral("market"), QStringLiteral("weather today")};
    for (qsizetype i = 0; i < bodies.size(); ++i) {
        const QString title = i % 3 == 0 ? QStringLiteral("Market %1").arg(i)
                                         : QStringLiteral("Post %1").arg(i);
        tide::test::addArticle(storage, feed,
                               tide::test::article(QStringLiteral("g%1").arg(i), title,
                                                   bodies.at(i)));
    }
    const auto ranked = [&](const QString& function, const QString& match) {
        return storage.run([&](tide::storage::StorageContext& context) {
            QVector<QPair<qint64, double>> rows;
            tide::storage::Statement statement(
                context.db,
                QStringLiteral("SELECT rowid, %1(article_fts, 5.0, 1.0, 2.0, 3.0) AS score "
                               "FROM article_fts WHERE article_fts MATCH ?1 "
                               "ORDER BY score, rowid")
                    .arg(function),
                "compare rankings");
            REQUIRE_FALSE(statement.failure());
            REQUIRE_FALSE(statement.bind(1, match));
            bool hasRow = false;
            while (!statement.step(&hasRow) && hasRow) {
                rows.append({statement.integer64(0), statement.real(1)});
            }
            return rows;
        });
    };

    for (const QString& match :
         {QStringLiteral("\"market\""), QStringLiteral("\"market update\""),
          QStringLiteral("\"market\" \"today\""), QStringLiteral("\"market\" OR \"weather\""),
          QStringLiteral("title:\"market\"")}) {
        INFO(match.toStdString());
        const auto expected = ranked(QStringLiteral("bm25"), match);
        const auto actual = ranked(QStringLiteral("tide_rank"), match);
        REQUIRE(expected.size() >= 2);
        REQUIRE(actual.size() == expected.size());
        const bool severalPhrases = match.count(QLatin1Char('"')) > 2;
        for (qsizetype i = 0; i < expected.size(); ++i) {
            CHECK(actual.at(i).first == expected.at(i).first);
            // With several phrases the value itself is bm25's.
            if (severalPhrases) {
                CHECK_THAT(actual.at(i).second,
                           Catch::Matchers::WithinRel(expected.at(i).second, 1e-12));
            }
        }
    }
}
