// The YouTube adapter, and what T7.2 asks of all three feed-backed adapters: the source settings
// each one stores, an empty feed, and the poll floors.
#include <catch2/catch_test_macros.hpp>

#include <QJsonDocument>
#include <QJsonObject>

#include "core/schedule_math.h"
#include "integration/area_helpers.h"
#include "net/http_fetcher.h"
#include "services/sources/source_adapters.h"
#include "services/sources/source_parser.h"

namespace tide {
namespace {

using services::SourceResolveStatus;
using test::finished;

constexpr qint64 kNow = 1'798'000'000;
const QByteArray kChannelId = "UCabcdefghij0123456789AB";

QByteArray entry(const QByteArray& video) {
    return "<entry><id>yt:video:" + video + "</id><yt:videoId>" + video +
           "</yt:videoId><title>Video " + video +
           "</title><link rel=\"alternate\" href=\"https://www.youtube.com/watch?v=" + video +
           "\"/><published>2026-06-01T10:00:00+00:00</published><media:group>"
           "<media:title>Video " + video + "</media:title><media:content url="
           "\"https://www.youtube.com/v/" + video + "?version=3\" type=\"video/mp4\"/>"
           "<media:thumbnail url=\"https://i.ytimg.com/vi/" + video + "/hq.jpg\"/>"
           "<media:description>About " + video + "</media:description></media:group></entry>";
}

QByteArray atom(const QByteArray& entries) {
    return "<?xml version=\"1.0\"?><feed xmlns:yt=\"http://www.youtube.com/xml/schemas/2015\" "
           "xmlns:media=\"http://search.yahoo.com/mrss/\" xmlns=\"http://www.w3.org/2005/Atom\">"
           "<link rel=\"self\" href=\"http://www.youtube.com/feeds/videos.xml\"/>"
           "<title>Channel</title>" + entries + "</feed>";
}

net::FetchResult answer(const QByteArray& body, const QString& url, const QString& type) {
    net::FetchResult result;
    result.status = net::FetchStatus::Ok;
    result.httpStatus = 200;
    result.finalUrl = QUrl(url);
    result.contentType = type;
    result.body = std::make_shared<const QByteArray>(body);
    return result;
}

QJsonObject config(const services::SourceResolveResult& result) {
    return QJsonDocument::fromJson(result.subscription.configJson.toUtf8()).object();
}

}  // namespace

TEST_CASE("YouTube stores the channel or playlist id and reads a handle's page once",
          "[adapter_youtube]") {
    test::LocalHttpFixture http;
    const test::ScriptedRoute videos =
        test::ScriptedRoute().respond(200, atom(entry("one")), "application/atom+xml");
    http.route("/feeds/videos.xml?channel_id=" + kChannelId, videos);
    http.route("/feeds/videos.xml?playlist_id=PL123", videos);
    http.route("/@tide", test::ScriptedRoute().respond(
                             200, "<html><meta itemprop=\"channelId\" content=\"" + kChannelId +
                                      "\"></html>",
                             "text/html"));

    net::HttpFetcher fetcher(test::fixtureOptions());
    services::SourceOptions options;
    options.youTube = http.url("");
    services::YouTubeAdapter adapter(fetcher, options);
    const auto resolve = [&](const QString& input) {
        return finished(adapter.resolve({{QStringLiteral("channel"), input}}));
    };
    const QString id = QString::fromLatin1(kChannelId);

    for (const QString& input :
         {QStringLiteral("@tide"), QStringLiteral("https://www.youtube.com/channel/") + id}) {
        INFO(input.toStdString());
        const auto result = resolve(input);
        REQUIRE(result.ok());
        CHECK(result.subscription.url
              == http.url("/feeds/videos.xml?channel_id=" + kChannelId).toString());
        CHECK(config(result) == QJsonObject{{QStringLiteral("channel_id"), id}});
    }

    const auto playlist = resolve(QStringLiteral("https://www.youtube.com/playlist?list=PL123"));
    REQUIRE(playlist.ok());
    CHECK(playlist.subscription.url
          == http.url("/feeds/videos.xml?playlist_id=PL123").toString());
    CHECK(config(playlist)
          == QJsonObject{{QStringLiteral("playlist_id"), QStringLiteral("PL123")}});

    REQUIRE(resolve(QStringLiteral("@TIDE")).ok());
    CHECK(http.hits("/@tide") == 1);
}

TEST_CASE("YouTube entries keep their ids and lead to the watch page", "[adapter_youtube]") {
    Feed feed;
    feed.url = QStringLiteral("https://www.youtube.com/feeds/videos.xml?channel_id=")
               + QString::fromLatin1(kChannelId);
    feed.sourceKind = SourceKind::YouTube;
    const auto read = [&] {
        return services::parseSource(
            feed, answer(atom(entry("one") + entry("two") + entry("three")), feed.url,
                         QStringLiteral("application/atom+xml")),
            kNow);
    };
    const auto first = read();
    const auto second = read();
    REQUIRE(first.ok());
    REQUIRE(second.ok());
    REQUIRE(first.feed.items.size() == 3);
    REQUIRE(second.feed.items.size() == 3);
    const QStringList videos{QStringLiteral("one"), QStringLiteral("two"),
                             QStringLiteral("three")};
    for (qsizetype i = 0; i < 3; ++i) {
        const ParsedItem& item = first.feed.items[i];
        CHECK(item.guid == QStringLiteral("yt:video:") + videos[i]);
        CHECK(second.feed.items[i].guid == item.guid);
        CHECK(item.url.toString() == QStringLiteral("https://www.youtube.com/watch?v=") + videos[i]);
        CHECK(item.html.contains(QStringLiteral("About ") + videos[i]));
        CHECK(std::any_of(item.enclosures.cbegin(), item.enclosures.cend(),
                          [&](const ParsedEnclosure& e) {
                              return e.url.toString().endsWith(videos[i] + QStringLiteral("/hq.jpg"));
                          }));
    }
}

TEST_CASE("Mastodon stores its instance with the account or the hashtag", "[adapter_youtube]") {
    test::LocalHttpFixture http;
    const test::ScriptedRoute rss = test::ScriptedRoute().respond(
        200, "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>A</title>"
             "</channel></rss>");
    http.route("/@alice.rss", rss);
    http.route("/tags/qt.rss", rss);
    net::HttpFetcher fetcher(test::fixtureOptions());
    services::SourceOptions options;
    options.mastodonOriginForTests = http.url("/");
    services::MastodonAdapter adapter(fetcher, options);
    const auto resolve = [&](const QString& input) {
        return finished(adapter.resolve({{QStringLiteral("account"), input}}));
    };

    const auto account = resolve(QStringLiteral("@alice@social.example"));
    REQUIRE(account.ok());
    CHECK(config(account)
          == QJsonObject{{QStringLiteral("instance"), QStringLiteral("social.example")},
                         {QStringLiteral("handle"), QStringLiteral("alice")}});
    const auto tag = resolve(QStringLiteral("https://social.example/tags/qt"));
    REQUIRE(tag.ok());
    CHECK(config(tag) == QJsonObject{{QStringLiteral("instance"), QStringLiteral("social.example")},
                                     {QStringLiteral("tag"), QStringLiteral("qt")}});
}

TEST_CASE("A source with no entries is fine, and each keeps its poll floor", "[adapter_youtube]") {
    struct Case {
        SourceKind kind;
        QByteArray body;
        int floor;
    };
    const QByteArray rss = "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>Empty"
                           "</title><link>https://example.com/</link></channel></rss>";
    for (const Case& source : {Case{SourceKind::YouTube, atom({}), 15},
                               Case{SourceKind::GoogleNews, rss, 30},
                               Case{SourceKind::Mastodon, rss, 15}}) {
        INFO(static_cast<int>(source.kind));
        Feed feed;
        feed.url = QStringLiteral("https://source.example/feed");
        feed.sourceKind = source.kind;
        const auto parsed = services::parseSource(
            feed, answer(source.body, feed.url, QStringLiteral("application/xml")), kNow);
        REQUIRE(parsed.ok());
        CHECK(parsed.feed.items.isEmpty());
        // A user asking for every minute gets the floor.
        CHECK(core::effectiveIntervalMinutes(1, 30, parsed.feed.ttlMinutes) == source.floor);
    }
}

}  // namespace tide
