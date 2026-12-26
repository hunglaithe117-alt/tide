// ContentExtractor against a local site: what is stored for success and failure, the background
// queue and cancellation.
#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>

#include "integration/area_helpers.h"
#include "net/http_fetcher.h"
#include "services/content_extractor.h"

namespace tide {
namespace {

using services::ContentExtractor;
using services::ExtractionOutcome;
using test::finished;
using test::scalar;

constexpr qint64 kClock = 1'800'000'000;

QByteArray articlePage(int sentences, const QByteArray& extra = {}) {
    QByteArray html = "<html><head><title>T</title></head><body><nav><a href=\"/\">Home</a></nav>"
                      "<article>";
    for (int i = 0; i < sentences; ++i) {
        html += "<p>This sentence number " + QByteArray::number(i) +
                " carries, with commas, enough ordinary words to count.</p>";
    }
    return html + extra + "</article><footer>Imprint</footer></body></html>";
}

struct Site {
    test::StorageFixture storage;
    test::LocalHttpFixture http;
    net::HttpFetcher fetcher{test::fixtureOptions()};
    ContentExtractor extractor{storage.engine(), fetcher, storage.settings()};
    qint64 feedId = storage.addFeed(test::feedNamed(QStringLiteral("a")));
    int next = 0;

    Site() {
        extractor.setClock([] { return kClock; });
    }

    qint64 addAt(const QString& url, const QString& text = QStringLiteral("A short teaser [...]")) {
        storage::IngestArticle article =
            test::article(QStringLiteral("g%1").arg(++next), QStringLiteral("Title"), text);
        article.url = url;
        return test::addArticle(storage, feedId, article);
    }
    qint64 add(const QByteArray& path) { return addAt(http.url(path).toString()); }
    QString field(qint64 id, const char* column) {
        return scalar(storage, QStringLiteral("SELECT %1 FROM article WHERE id=%2")
                                   .arg(QLatin1String(column))
                                   .arg(id));
    }
    int status(qint64 id) { return field(id, "extract_status").toInt(); }
    void page(const QByteArray& path, const QByteArray& body,
              const QByteArray& type = "text/html; charset=utf-8") {
        http.route(path, test::ScriptedRoute().respond(200, body, type));
    }
    ExtractionOutcome extract(qint64 id) { return finished(extractor.extract(id)); }
};

int asInt(ExtractStatus status) { return static_cast<int>(status); }

}  // namespace

TEST_CASE("Teasers are recognised by length or by how their text ends", "[extraction]") {
    CHECK(ContentExtractor::looksTruncated(0, QString()));
    CHECK(ContentExtractor::looksTruncated(119, QStringLiteral("end.")));
    CHECK_FALSE(ContentExtractor::looksTruncated(120, QStringLiteral("end.")));
    for (const char* tail : {"and then [...]", "and then [\u2026]", "and then\u2026", "and then...",
                             "Read more", "read more \u2192", "Continue reading \u00bb"}) {
        INFO(tail);
        CHECK(ContentExtractor::looksTruncated(500, QString::fromUtf8(tail)));
    }
    CHECK_FALSE(ContentExtractor::looksTruncated(500, QStringLiteral("We read more books.")));
    CHECK_FALSE(ContentExtractor::looksTruncated(500, QStringLiteral("Wait... then it ended.")));
}

TEST_CASE("Extraction stores sanitized page text next to the feed's own", "[extraction]") {
    Site site;
    site.page("/full", articlePage(20, "<p onclick=\"x()\">Last words.</p><script>bad()</script>"));
    const qint64 id = site.add("/full");
    const QString feedHtml = site.field(id, "content_html");
    QSignalSpy started(&site.extractor, &ContentExtractor::started);
    QSignalSpy done(&site.extractor, &ContentExtractor::finished);

    const ExtractionOutcome outcome = site.extract(id);

    CHECK(outcome.status == ExtractStatus::Succeeded);
    CHECK(outcome.error.isEmpty());
    CHECK(started.size() == 1);
    CHECK(done.size() == 1);
    CHECK_FALSE(site.extractor.isExtracting(id));
    CHECK(site.status(id) == asInt(ExtractStatus::Succeeded));
    CHECK(site.field(id, "extracted_at") == QString::number(kClock));
    CHECK(site.field(id, "content_html") == feedHtml);
    const QString extracted = site.field(id, "extracted_html");
    CHECK(extracted.contains(QStringLiteral("sentence number 19")));
    CHECK_FALSE(extracted.contains(QStringLiteral("onclick")));
    CHECK_FALSE(extracted.contains(QStringLiteral("bad()")));
    CHECK_FALSE(extracted.contains(QStringLiteral("Imprint")));
    // The teaser was thin, so search and reading aloud now cover the full text.
    CHECK(site.field(id, "content_text").contains(QStringLiteral("sentence number 19")));
    CHECK(site.field(id, "word_count").toInt() > 120);

    // A stored result answers at once.
    CHECK(site.extract(id).status == ExtractStatus::Succeeded);
    CHECK(site.http.hits("/full") == 1);
}

TEST_CASE("Extraction keeps the text of an article that was not thin", "[extraction]") {
    Site site;
    site.page("/long", articlePage(40));
    const QString text = QStringLiteral("word ").repeated(150) + QStringLiteral("[...]");
    const qint64 id = site.addAt(site.http.url("/long").toString(), text);

    REQUIRE(site.extract(id).status == ExtractStatus::Succeeded);
    CHECK(site.field(id, "content_text") == text);
    CHECK(site.field(id, "word_count") == QStringLiteral("151"));
}

TEST_CASE("Extraction records why a page gave nothing, and tries again when asked",
          "[extraction]") {
    Site site;
    site.page("/thin", articlePage(1));
    site.page("/pdf", "%PDF-1.4", "application/pdf");
    site.page("/blank", "<html><body></body></html>");
    site.http.route("/gone", test::ScriptedRoute().status(404));

    const qint64 gone = site.add("/gone");
    const ExtractionOutcome missing = site.extract(gone);
    CHECK(missing.status == ExtractStatus::Failed);
    CHECK(missing.error.contains(QStringLiteral("404")));
    CHECK(site.status(gone) == asInt(ExtractStatus::Failed));

    for (const char* path : {"/pdf", "/blank"}) {
        const qint64 id = site.add(path);
        const ExtractionOutcome outcome = site.extract(id);
        INFO(path);
        CHECK(outcome.status == ExtractStatus::Failed);
        CHECK_FALSE(outcome.error.isEmpty());
        CHECK(site.status(id) == asInt(ExtractStatus::Failed));
        CHECK(site.field(id, "extracted_html").isEmpty());
    }

    const qint64 thin = site.add("/thin");
    CHECK(site.extract(thin).status == ExtractStatus::Skipped);
    CHECK(site.status(thin) == asInt(ExtractStatus::Skipped));
    CHECK(site.field(thin, "content_text") == QStringLiteral("A short teaser [...]"));

    // The site recovers; asking again fetches again.
    site.page("/gone", articlePage(20));
    CHECK(site.extract(gone).status == ExtractStatus::Succeeded);
    CHECK(site.status(gone) == asInt(ExtractStatus::Succeeded));
    CHECK(site.http.hits("/gone") == 2);
}

TEST_CASE("Extraction answers for articles it cannot fetch", "[extraction]") {
    Site site;
    const ExtractionOutcome unknown = site.extract(999);
    CHECK(unknown.status == ExtractStatus::NotAttempted);
    CHECK_FALSE(unknown.error.isEmpty());

    for (const char* url : {"", "mailto:a@example.com", "file:///etc/hosts", "not a url"}) {
        const qint64 id = site.addAt(QString::fromLatin1(url));
        const ExtractionOutcome outcome = site.extract(id);
        INFO(url);
        CHECK(outcome.status == ExtractStatus::Failed);
        CHECK_FALSE(outcome.error.isEmpty());
    }
}

TEST_CASE("Extraction reads the charset the server names", "[extraction]") {
    Site site;
    site.page("/latin", articlePage(20, "<p>Caf\xe9 cr\xe8me, served with a long explanation.</p>"),
              "text/html; charset=ISO-8859-1");
    const qint64 id = site.add("/latin");
    REQUIRE(site.extract(id).status == ExtractStatus::Succeeded);
    CHECK(site.field(id, "content_text").contains(QString::fromUtf8("Caf\u00e9 cr\u00e8me")));
}

TEST_CASE("The background queue takes new teasers only, one page per site", "[extraction]") {
    Site site;
    site.http.route("/slow", test::ScriptedRoute().hangForever());
    const qint64 first = site.add("/slow");
    const qint64 second = site.add("/slow");
    const qint64 third = site.add("/slow");
    const qint64 whole = site.addAt(site.http.url("/slow").toString(),
                                    QStringLiteral("word ").repeated(200));
    const qint64 noPage = site.addAt(QString());
    const qint64 tried = site.add("/slow");
    test::execute(site.storage,
                  QStringLiteral("UPDATE article SET extract_status=2 WHERE id=%1").arg(tried));

    services::PostIngestEvent event;
    event.insertedIds = {first, second, third, whole, noPage, tried};
    site.extractor.articlesCommitted(event);
    REQUIRE(test::waitFor([&] { return site.extractor.isExtracting(first); },
                          5'000 * test::kTimeScale));
    CHECK_FALSE(site.extractor.isExtracting(second));
    CHECK(site.extractor.queuedCount() == 2);

    // The reader's article goes ahead of the queue.
    site.page("/now", articlePage(20));
    const qint64 wanted = site.add("/now");
    CHECK(site.extract(wanted).status == ExtractStatus::Succeeded);
    CHECK(site.extractor.queuedCount() == 2);

    site.extractor.stop();
    CHECK(site.extractor.queuedCount() == 0);
    CHECK_FALSE(site.extractor.isExtracting(first));
    CHECK(site.status(first) == asInt(ExtractStatus::NotAttempted));
}

TEST_CASE("The background queue stores results and stays off when the setting is off",
          "[extraction]") {
    Site site;
    site.page("/full", articlePage(20));
    const qint64 id = site.add("/full");
    services::PostIngestEvent event;
    event.insertedIds = {id};

    REQUIRE(site.storage.settings().set(QStringLiteral("reading.auto_extract_truncated"), false));
    site.extractor.articlesCommitted(event);
    CHECK_FALSE(test::waitFor([&] { return site.extractor.isExtracting(id); }, 200));
    CHECK(site.http.hits("/full") == 0);

    REQUIRE(site.storage.settings().set(QStringLiteral("reading.auto_extract_truncated"), true));
    QSignalSpy done(&site.extractor, &ContentExtractor::finished);
    site.extractor.articlesCommitted(event);
    REQUIRE(test::waitFor([&] { return done.size() == 1; }, 10'000 * test::kTimeScale));
    CHECK(site.status(id) == asInt(ExtractStatus::Succeeded));
}

TEST_CASE("Asking twice shares one request, and stop answers everyone waiting", "[extraction]") {
    Site site;
    site.page("/full", articlePage(20));
    const qint64 id = site.add("/full");
    auto first = site.extractor.extract(id);
    auto second = site.extractor.extract(id);
    CHECK(finished(first).status == ExtractStatus::Succeeded);
    CHECK(finished(second).status == ExtractStatus::Succeeded);
    CHECK(site.http.hits("/full") == 1);

    site.http.route("/slow", test::ScriptedRoute().hangForever());
    const qint64 slow = site.add("/slow");
    auto waiting = site.extractor.extract(slow);
    REQUIRE(test::waitFor([&] { return site.http.hits("/slow") == 1; },
                          5'000 * test::kTimeScale));
    site.extractor.stop();
    const ExtractionOutcome outcome = finished(waiting);
    CHECK(outcome.status == ExtractStatus::NotAttempted);
    CHECK_FALSE(outcome.error.isEmpty());
    CHECK(site.status(slow) == asInt(ExtractStatus::NotAttempted));
}

}  // namespace tide
