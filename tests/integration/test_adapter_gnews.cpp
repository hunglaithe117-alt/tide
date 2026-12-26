// The Google News source adapter against a local server.
#include <catch2/catch_test_macros.hpp>

#include <QUrlQuery>

#include "integration/area_helpers.h"
#include "net/http_fetcher.h"
#include "services/sources/source_adapters.h"

namespace tide {
namespace {

using services::GoogleNewsAdapter;
using services::SourceResolveStatus;
using services::SourceValues;
using test::finished;

const QByteArray kFeed = R"(<?xml version="1.0"?><rss version="2.0"><channel>
<title>"qt" - Google News</title><link>https://news.google.com/search?q=qt</link>
<item><title>Headline - The Paper</title>
<link>https://news.google.com/rss/articles/CBMiabc?oc=5</link><guid isPermaLink="false">abc</guid>
<pubDate>Mon, 01 Jun 2026 10:00:00 GMT</pubDate>
<source url="https://paper.example">The Paper</source></item></channel></rss>)";

struct News {
    test::LocalHttpFixture http;
    net::HttpFetcher fetcher{test::fixtureOptions()};
    services::SourceOptions options;
    std::unique_ptr<GoogleNewsAdapter> adapter;

    News() {
        options.googleNews = http.url("/");
        adapter = std::make_unique<GoogleNewsAdapter>(fetcher, options);
    }
    services::SourceResolveResult resolve(const SourceValues& values) {
        return finished(adapter->resolve(values));
    }
    // What a server would read from the last request.
    QString sent(const char* name) const {
        QByteArray path = http.requests().last().path;
        const QByteArray query = path.mid(path.indexOf('?') + 1);
        for (const QByteArray& pair : query.split('&')) {
            const qsizetype equals = pair.indexOf('=');
            if (pair.left(equals) != name) continue;
            QByteArray value = pair.mid(equals + 1);
            value.replace('+', ' ');
            return QString::fromUtf8(QByteArray::fromPercentEncoding(value));
        }
        return {};
    }
    // The fixture routes by the whole request path, query included.
    void serve(const SourceValues& values, const test::ScriptedRoute& route) {
        resolve(values);
        http.route(http.requests().last().path, route);
    }
};

SourceValues search(const QString& term) { return {{QStringLiteral("query"), term}}; }

}  // namespace

TEST_CASE("Google News builds the search feed address with English US as default",
          "[adapter_gnews]") {
    News news;
    news.serve(search(QStringLiteral("qt")), test::ScriptedRoute().respond(200, kFeed));
    const auto result = news.resolve(search(QStringLiteral("  qt  ")));

    REQUIRE(result.status == SourceResolveStatus::Ok);
    CHECK(news.http.requests().last().path.startsWith("/rss/search?"));
    CHECK(news.sent("q") == QStringLiteral("qt"));
    CHECK(news.sent("hl") == QStringLiteral("en"));
    CHECK(news.sent("gl") == QStringLiteral("US"));
    CHECK(news.sent("ceid") == QStringLiteral("US:en"));
    CHECK(result.subscription.kind == SourceKind::GoogleNews);
    CHECK(result.subscription.url.contains(QStringLiteral("/rss/search?q=qt")));
    CHECK(result.subscription.title == QStringLiteral("\"qt\" - Google News"));
    REQUIRE(result.preview.items.size() == 1);
    CHECK(result.preview.items[0].url.toString().contains(QStringLiteral("/rss/articles/CBMiabc")));
}

TEST_CASE("Google News sends every search term as typed", "[adapter_gnews]") {
    News news;
    for (const char* term : {"Qt C++ macOS", "M&A = growth", "100% #1", "ti\u1ebfng Vi\u1ec7t",
                             "\"exact phrase\" -minus"}) {
        const QString text = QString::fromUtf8(term);
        news.resolve(search(text));
        INFO(term);
        CHECK(news.sent("q") == text);
        CHECK(news.sent("ceid") == QStringLiteral("US:en"));
    }
}

TEST_CASE("Google News keeps the language and region of a pasted address", "[adapter_gnews]") {
    News news;
    const auto values = [&](const char* input) {
        return news.adapter->valuesFromInput(QString::fromLatin1(input));
    };
    const auto vietnam =
        values("https://news.google.com/search?q=qt+c%2B%2B&hl=vi&gl=VN&ceid=VN%3Avi");
    REQUIRE(vietnam);
    CHECK(vietnam->value(QStringLiteral("query")) == QStringLiteral("qt c++"));
    news.resolve(*vietnam);
    CHECK(news.sent("q") == QStringLiteral("qt c++"));
    CHECK(news.sent("hl") == QStringLiteral("vi"));
    CHECK(news.sent("gl") == QStringLiteral("VN"));
    CHECK(news.sent("ceid") == QStringLiteral("VN:vi"));

    const auto american = values("news.google.com/search?q=M%26A&hl=en-US&gl=US&ceid=US:en");
    REQUIRE(american);
    CHECK(american->value(QStringLiteral("query")) == QStringLiteral("M&A"));
    news.resolve(*american);
    CHECK(news.sent("ceid") == QStringLiteral("US:en"));

    const auto partial = values("https://news.google.com/search?q=x&hl=fr&gl=FR");
    REQUIRE(partial);
    news.resolve(*partial);
    CHECK(news.sent("ceid") == QStringLiteral("FR:fr"));

    CHECK_FALSE(values("https://news.google.com/topics/CAAqabc"));
    CHECK_FALSE(values("https://news.google.com/search?q=%20"));
    CHECK_FALSE(values("https://google.com/search?q=x"));
    CHECK_FALSE(values("qt news"));
}

TEST_CASE("Google News needs a query and reports server errors", "[adapter_gnews]") {
    News news;
    const auto empty = news.resolve(search(QStringLiteral("   ")));
    CHECK(empty.status == SourceResolveStatus::InvalidInput);
    REQUIRE(empty.fieldErrors.size() == 1);
    CHECK(empty.fieldErrors[0].key == QStringLiteral("query"));
    CHECK(news.http.requests().isEmpty());

    news.serve(search(QStringLiteral("busy")), test::ScriptedRoute().status(429));
    const auto limited = news.resolve(search(QStringLiteral("busy")));
    CHECK(limited.status == SourceResolveStatus::Failed);
    CHECK_FALSE(limited.error.isEmpty());
}

}  // namespace tide
