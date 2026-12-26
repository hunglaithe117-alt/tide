#include <catch2/catch_test_macros.hpp>

#include <QHash>
#include <QString>
#include <QTimeZone>

#include "core/search_query.h"

using tide::core::ISearchNameResolver;
using tide::core::parseSearchQuery;
using tide::core::SearchNameKind;
using tide::core::SearchParseContext;
using tide::core::SearchQuery;

namespace {

constexpr qint64 kNow = 1700000000;  // 2023-11-14 22:13:20 UTC, already 15 November at +07:00.

class FakeResolver final : public ISearchNameResolver {
public:
    QVector<qint64> feedIds(const QString& name) const override { return feeds.value(name); }
    QVector<qint64> folderIds(const QString& name) const override { return folders.value(name); }
    QVector<qint64> tagIds(const QString& name) const override { return tags.value(name); }

    QHash<QString, QVector<qint64>> feeds{{QStringLiteral("LWN"), {7}},
                                          {QStringLiteral("Hacker News"), {8}},
                                          {QStringLiteral("News"), {1, 2}},
                                          {QStringLiteral("42"), {5}}};
    QHash<QString, QVector<qint64>> folders{{QStringLiteral("Tech"), {3}}};
    QHash<QString, QVector<qint64>> tags{{QStringLiteral("later"), {4}}};
};

SearchQuery parse(const char* input) {
    static const FakeResolver kResolver;
    SearchParseContext context;
    context.now = kNow;
    context.zone = QTimeZone::utc();
    context.resolver = &kResolver;
    return parseSearchQuery(QString::fromUtf8(input), context);
}

std::string match(const char* input) {
    return parse(input).matchExpression.toStdString();
}

}  // namespace

TEST_CASE("test_search_query_quotes_every_term", "[search_query]") {
    CHECK(match("C++") == "\"C++\"");
    CHECK(match("foo bar") == "\"foo\" \"bar\"");
    CHECK(match("\"foo bar\" baz") == "\"foo bar\" \"baz\"");
    CHECK(match("say\"hi") == "\"say\"\"hi\"");
    CHECK(match("a OR b AND NOT NEAR(c)") == "\"a\" \"OR\" \"b\" \"AND\" \"NOT\" \"NEAR(c)\"");
    CHECK(match("title:foo ^bar baz*") == "\"title:foo\" \"^bar\" \"baz*\"");
    CHECK(match("foo foo") == "\"foo\"");
}

TEST_CASE("test_search_query_negation", "[search_query]") {
    CHECK(match("\"foo bar\" -baz") == "\"foo bar\" NOT \"baz\"");
    CHECK(match("-baz foo") == "\"foo\" NOT \"baz\"");
    CHECK(match("foo -a -\"b c\"") == "\"foo\" NOT (\"a\" OR \"b c\")");
    CHECK(match("well-known") == "\"well-known\"");
    CHECK(match("foo - bar") == "\"foo\" \"bar\"");
    CHECK(parse("foo -baz").excludedTerms.isEmpty());
}

TEST_CASE("test_search_query_pure_negation_goes_to_excluded_terms", "[search_query]") {
    const SearchQuery query = parse("-crypto -\"get rich\" is:unread");
    CHECK(query.matchExpression.isEmpty());
    CHECK(query.excludedTerms == QStringList{QStringLiteral("crypto"), QStringLiteral("get rich")});
    CHECK(query.excludedMatch().toStdString() == "\"crypto\" OR \"get rich\"");
    CHECK(!query.sortRelevance);
    CHECK(!query.isEmpty());
}

TEST_CASE("test_search_query_input_without_words_is_empty", "[search_query]") {
    for (const char* input :
         {"", "   ", "\"", "\"\"", "*", "-", "--", "-*", "( )", "\"***\"", "+ :"}) {
        INFO(input);
        const SearchQuery query = parse(input);
        CHECK(query.isEmpty());
        CHECK(query.excludedMatch().isEmpty());
    }
    CHECK(match("C++ ***") == "\"C++\"");
    CHECK(match("\"unclosed phrase") == "\"unclosed phrase\"");
}

TEST_CASE("test_search_query_state_filters", "[search_query]") {
    CHECK(parse("is:unread").filters.isUnread == true);
    CHECK(parse("IS:Read").filters.isUnread == false);
    CHECK(parse("is:starred").filters.isStarred == true);
    CHECK(parse("has:note").filters.hasNote == true);
    CHECK(parse("is:unread is:read").filters.isUnread == false);
    CHECK(parse("is:unread").matchExpression.isEmpty());

    CHECK(parse("is:purple").filters.isEmpty());
    CHECK(match("is:purple") == "\"is:purple\"");
    CHECK(match("has:video") == "\"has:video\"");
    CHECK(match("sao:abc") == "\"sao:abc\"");
    CHECK(match("https://example.com/x") == "\"https://example.com/x\"");
    CHECK(match("-is:unread foo") == "\"foo\" NOT \"is:unread\"");
}

TEST_CASE("test_search_query_name_filters", "[search_query]") {
    const SearchQuery query =
        parse("feed:LWN folder:Tech tag:later is:unread after:7d \"C++\" -draft");
    CHECK(query.filters.feedId == 7);
    CHECK(query.filters.folderId == 3);
    CHECK(query.filters.tagId == 4);
    CHECK(query.filters.isUnread == true);
    CHECK(query.filters.after == kNow - 7 * 86400);
    CHECK(query.matchExpression.toStdString() == "\"C++\" NOT \"draft\"");
    CHECK(query.sortRelevance);
    CHECK(query.unresolved.isEmpty());
    CHECK(query.ambiguous.isEmpty());

    CHECK(parse("feed:\"Hacker News\" x").filters.feedId == 8);
    CHECK(parse("feed:\"Hacker News").filters.feedId == 8);
    CHECK(match("feed: LWN") == "\"feed:\" \"LWN\"");
    CHECK(match("feed:\"\"") == "\"feed:\"");
}

TEST_CASE("test_search_query_feed_by_id", "[search_query]") {
    CHECK(parse("feed:12").filters.feedId == 12);
    CHECK(parse("feed:42").filters.feedId == 5);  // A feed really named "42".
    CHECK(!parse("feed:-3").filters.feedId.has_value());
    CHECK(!parse("feed:99999999999999999999").filters.feedId.has_value());
}

TEST_CASE("test_search_query_unknown_and_ambiguous_names_are_reported", "[search_query]") {
    const SearchQuery ambiguous = parse("feed:News");
    CHECK(!ambiguous.filters.feedId.has_value());
    CHECK(!ambiguous.filters.isEmpty());
    REQUIRE(ambiguous.ambiguous.size() == 1);
    CHECK(ambiguous.ambiguous.at(0).kind == SearchNameKind::Feed);
    CHECK(ambiguous.ambiguous.at(0).candidates == QVector<qint64>{1, 2});

    const SearchQuery unknown = parse("tag:nope");
    REQUIRE(unknown.unresolved.size() == 1);
    CHECK(unknown.unresolved.at(0).kind == SearchNameKind::Tag);
    CHECK(unknown.unresolved.at(0).name == QLatin1String("nope"));

    const SearchQuery noResolver = parseSearchQuery(QStringLiteral("folder:Tech"), {});
    CHECK(noResolver.unresolved.size() == 1);
    CHECK(noResolver.filters.folderName == QLatin1String("Tech"));
}

TEST_CASE("test_search_query_dates", "[search_query]") {
    CHECK(parse("after:2023-11-01").filters.after == 1698796800);
    CHECK(parse("before:2023-11-01").filters.before == 1698796800);
    CHECK(parse("after:today").filters.after == 1699920000);
    CHECK(parse("before:30d").filters.before == kNow - 30 * 86400);
    CHECK(parse("after:0d").filters.after == kNow);

    for (const char* bad :
         {"after:tomorrow", "after:2023-02-30", "after:2023-1-1", "after:d", "after:-7d",
          "after:36501d", "after:99999999999999d", "after:7 d", "before:1.5d", "after:"}) {
        INFO(bad);
        CHECK(!parse(bad).filters.after.has_value());
        CHECK(!parse(bad).filters.before.has_value());
    }
}

TEST_CASE("test_search_query_dates_use_the_given_zone", "[search_query]") {
    SearchParseContext context;
    context.now = kNow;
    context.zone = QTimeZone(7 * 3600);
    CHECK(parseSearchQuery(QStringLiteral("after:today"), context).filters.after ==
          1700006400 - 7 * 3600);
    CHECK(parseSearchQuery(QStringLiteral("after:2023-11-01"), context).filters.after ==
          1698796800 - 7 * 3600);
}

TEST_CASE("test_search_query_control_characters_split_words", "[search_query]") {
    const QString input = QStringLiteral("foo") + QChar(u'\0') + QStringLiteral("bar\n\tbaz");
    CHECK(parseSearchQuery(input, {}).matchExpression.toStdString() == "\"foo\" \"bar\" \"baz\"");
}

TEST_CASE("test_search_query_huge_input_is_bounded", "[search_query]") {
    QString input;
    for (int i = 0; i < 100000; ++i) input += QStringLiteral("w%1 ").arg(i);
    CHECK(parseSearchQuery(input, {}).matchExpression.count(u'"') == 2 * 64);
}
