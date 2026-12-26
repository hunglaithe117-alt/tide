// Gaps found by the record check: video descriptions, IMAP sign-in hints, and secrets that must
// leave with their feed. Everything is local: fixtures on 127.0.0.1 and an in-memory Keychain.
#include "core/ready_future.h"
#include <catch2/catch_test_macros.hpp>

#include <QHash>
#include <QSignalSpy>

#include "core/feed_parser.h"
#include "core/html_sanitizer.h"
#include "net/http_fetcher.h"
#include "services/fetch_scheduler.h"
#include "services/library.h"
#include "services/sources/source_adapters.h"
#include "services/sources/source_registry.h"
#include "support/local_imap_fixture.h"
#include "area_helpers.h"

namespace tide {
namespace {

using test::finished;

class Keychain final : public platform::IKeychainBridge {
public:
    bool setSecret(const QString& key, const QString& secret, QString*) override {
        secrets.insert(key, secret);
        return true;
    }
    std::optional<QString> getSecret(const QString& key, QString*) const override {
        if (!secrets.contains(key)) return std::nullopt;
        return secrets.value(key);
    }
    bool deleteSecret(const QString& key, QString*) override {
        secrets.remove(key);
        return true;
    }

    QHash<QString, QString> secrets;
};

class NoIngest final : public services::IFeedIngestor {
public:
    QFuture<services::IngestOutcome> ingest(services::IngestJob) override {
        services::IngestOutcome outcome;
        outcome.ok = true;
        return core::makeReadyFuture(outcome);
    }
};

ParsedFeed parsed(const QByteArray& body) {
    HttpMeta meta;
    meta.finalUrl = QUrl(QStringLiteral("https://www.youtube.com/feeds/videos.xml"));
    const ParseResult result = core::FeedParser::parse(body, meta);
    REQUIRE(result.ok);
    return result.feed;
}

QByteArray youTube(const QByteArray& group) {
    return "<?xml version=\"1.0\"?><feed xmlns:media=\"http://search.yahoo.com/mrss/\" "
           "xmlns=\"http://www.w3.org/2005/Atom\"><title>Channel</title><entry>"
           "<id>yt:video:abc</id><title>A video</title>"
           "<link rel=\"alternate\" href=\"https://www.youtube.com/watch?v=abc\"/>"
           "<published>2026-06-01T10:00:00Z</published><media:group>"
           "<media:title>A video</media:title>"
           "<media:content url=\"https://www.youtube.com/v/abc\" type=\"video/mp4\"/>" +
           group + "</media:group></entry></feed>";
}

services::SourceOptions imapOptions(const test::LocalImapFixture& server) {
    services::SourceOptions options;
    options.imap.policy.allowLoopback = true;
    options.imap.inactivityTimeoutMs = 5'000;
    options.imap.hardTimeoutMs = 10'000;
    options.imap.caCertificatesForTests = server.caCertificates();
    return options;
}

Feed mailbox(const test::LocalImapFixture& server) {
    Feed feed = test::feedNamed(QStringLiteral("mail"));
    feed.sourceKind = SourceKind::Imap;
    feed.url = QStringLiteral("imaps://alice@127.0.0.1:%1/INBOX").arg(server.port());
    feed.urlKey = QStringLiteral("imap:127.0.0.1:%1:alice:INBOX").arg(server.port());
    feed.sourceConfigJson =
        QStringLiteral(R"({"host":"127.0.0.1","port":%1,"username":"alice","mailbox":"INBOX"})")
            .arg(server.port());
    return feed;
}

}  // namespace

TEST_CASE("A video's media description becomes its body", "[svc_gaps]") {
    const ParsedFeed feed = parsed(youTube(
        "<media:description>First line\nhttps://example.com/x &amp; &lt;b&gt;\n\n"
        "Second &lt;script&gt;alert(1)&lt;/script&gt;</media:description>"));
    REQUIRE(feed.items.size() == 1);
    const ParsedItem& item = feed.items.constFirst();
    // Plain text stays text: paragraphs and line breaks survive, markup does not run.
    CHECK(item.html.startsWith(QStringLiteral("<p>First line<br>")));
    CHECK(item.html.contains(QStringLiteral("&lt;script&gt;")));
    CHECK(item.summary.contains(QStringLiteral("First line")));
    const auto clean = core::HtmlSanitizer::sanitize(item.html, item.url);
    CHECK_FALSE(clean.sanitizedHtml.contains(QStringLiteral("<script")));
    CHECK(clean.plainText.contains(QStringLiteral("Second")));
}

TEST_CASE("An HTML media description is sanitized like other content", "[svc_gaps]") {
    const ParsedFeed feed = parsed(youTube(
        "<media:description type=\"html\">&lt;p onclick=\"x()\"&gt;Hi&lt;/p&gt;"
        "&lt;script&gt;bad()&lt;/script&gt;</media:description>"));
    REQUIRE(feed.items.size() == 1);
    const auto clean =
        core::HtmlSanitizer::sanitize(feed.items.constFirst().html, feed.items.constFirst().url);
    CHECK(clean.sanitizedHtml == QStringLiteral("<p>Hi</p>"));
}

TEST_CASE("A media description never replaces a feed's own content", "[svc_gaps]") {
    const ParsedFeed rss = parsed(
        "<?xml version=\"1.0\"?><rss version=\"2.0\" "
        "xmlns:media=\"http://search.yahoo.com/mrss/\"><channel><title>C</title>"
        "<item><guid>1</guid><title>own</title><description>Own words</description>"
        "<media:description>Other</media:description></item>"
        "<item><guid>2</guid><title>bare</title><media:content url=\"https://example.com/a.mp4\">"
        "<media:description>Only here</media:description></media:content></item>"
        "</channel></rss>");
    REQUIRE(rss.items.size() == 2);
    for (const ParsedItem& item : rss.items) {
        if (item.guid == QStringLiteral("1")) {
            CHECK(item.html == QStringLiteral("Own words"));
        } else {
            CHECK(item.html == QStringLiteral("<p>Only here</p>"));
            CHECK(item.summary == QStringLiteral("Only here"));
        }
    }
}

TEST_CASE("A rejected IMAP login suggests an app password", "[svc_gaps]") {
    test::LocalImapFixture server;
    net::HttpFetcher fetcher;
    Keychain keychain;
    services::SourceRegistry sources(fetcher, &keychain, imapOptions(server));

    // While connecting a mailbox.
    services::ISourceAdapter* adapter = sources.adapterForKind(SourceKind::Imap);
    REQUIRE(adapter != nullptr);
    const auto resolved = finished(adapter->resolve(
        {{QStringLiteral("host"), QStringLiteral("127.0.0.1")},
         {QStringLiteral("port"), QString::number(server.port())},
         {QStringLiteral("username"), QStringLiteral("alice")},
         {QStringLiteral("password"), QStringLiteral("wrong")}}));
    CHECK_FALSE(resolved.ok());
    CHECK(resolved.error.contains(QStringLiteral("app password")));

    // On a later poll, where the message has to survive as the feed's last error.
    test::StorageFixture fixture;
    const qint64 id = fixture.addFeed(mailbox(server));
    keychain.secrets.insert(services::ImapAdapter::secretKeyForFeed(id), QStringLiteral("wrong"));
    NoIngest ingestor;
    services::SchedulerOptions options;
    options.transport = sources.transport();
    services::FetchScheduler scheduler(fixture.engine(), fetcher, fixture.settings(), ingestor,
                                       nullptr, std::move(options));
    QSignalSpy done(&scheduler, &services::FetchScheduler::feedFinished);
    scheduler.refresh({id});
    REQUIRE(test::waitFor([&done] { return done.size() == 1; }, 10'000 * test::kTimeScale));
    CHECK(fixture.feed(id).lastError.contains(QStringLiteral("app password")));
}

TEST_CASE("Unsubscribing removes the feed's password from the Keychain", "[svc_gaps]") {
    test::StorageFixture fixture;
    net::HttpFetcher fetcher;
    Keychain keychain;
    services::SourceRegistry sources(fetcher, &keychain);
    services::Library library(fixture.engine(), nullptr);
    library.setSecretStore(&sources);

    Feed imap = test::feedNamed(QStringLiteral("mail"));
    imap.sourceKind = SourceKind::Imap;
    const qint64 mail = fixture.addFeed(imap);
    const qint64 web = fixture.addFeed(test::feedNamed(QStringLiteral("web")));
    const QString mailKey = services::ImapAdapter::secretKeyForFeed(mail);
    keychain.secrets.insert(mailKey, QStringLiteral("s3cret"));
    keychain.secrets.insert(QStringLiteral("ai.api_key"), QStringLiteral("k"));

    CHECK(finished(library.removeFeed(web)).ok());
    CHECK(keychain.secrets.contains(mailKey));
    CHECK(finished(library.removeFeed(mail)).ok());
    CHECK_FALSE(keychain.secrets.contains(mailKey));
    CHECK(keychain.secrets.size() == 1);
}

}  // namespace tide
