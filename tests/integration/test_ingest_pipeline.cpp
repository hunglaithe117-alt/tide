// IngestPipeline: what gets stored, which sinks hear about it, rules on ingest and failures.
#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>

#include <memory>

#include "integration/area_helpers.h"
#include "services/ingest_pipeline.h"
#include "storage/repositories/rule_repository.h"

namespace tide {
namespace {

using services::IngestJob;
using services::IngestOutcome;
using services::PostIngestEvent;
using test::column;
using test::finished;
using test::scalar;

constexpr qint64 kNow = 1'798'000'000;

struct RecordingSink final : services::IPostIngestSink {
    explicit RecordingSink(QStringList* log = nullptr, const QString& name = {})
        : log(log), name(name) {}
    void articlesCommitted(const PostIngestEvent& event) override {
        events.append(event);
        if (log != nullptr) log->append(name);
        if (onCommit) onCommit(event);
    }
    void lateRuleNotification(const QVector<qint64>& ids) override { late.append(ids); }

    QStringList* log;
    QString name;
    std::function<void(const PostIngestEvent&)> onCommit;
    QVector<PostIngestEvent> events;
    QVector<QVector<qint64>> late;
};

QByteArray item(const QByteArray& guid, const QByteArray& title, const QByteArray& html,
                const QByteArray& date = "Mon, 01 Jun 2026 10:00:00 GMT") {
    QByteArray out = "<item><guid>" + guid + "</guid><title>" + title +
                     "</title><link>https://example.com/" + guid + "</link>";
    if (!date.isEmpty()) out += "<pubDate>" + date + "</pubDate>";
    return out + "<description><![CDATA[" + html + "]]></description></item>";
}

QByteArray rss(const QByteArray& items) {
    return "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>Parsed title</title>"
           "<link>https://example.com/</link><ttl>45</ttl>" +
           items + "</channel></rss>";
}

IngestJob jobFor(const Feed& feed, const QByteArray& body, qint64 at = kNow) {
    IngestJob job;
    job.feed = feed;
    job.response.status = net::FetchStatus::Ok;
    job.response.httpStatus = 200;
    job.response.contentType = QStringLiteral("application/rss+xml");
    job.response.finalUrl = QUrl(feed.url);
    job.response.etag = QStringLiteral("\"v1\"");
    job.response.body = std::make_shared<const QByteArray>(body);
    job.response.bytesRead = body.size();
    job.startedAt = at - 1;
    job.finishedAt = at;
    return job;
}

void addRule(test::StorageFixture& fixture, const QString& match, const QString& actions,
             core::RuleScope scope = core::RuleScope::All, qint64 scopeId = 0) {
    fixture.run([&](storage::StorageContext& context) {
        storage::StoredRule rule;
        rule.name = QStringLiteral("rule");
        rule.definition.matchJson = match;
        rule.definition.actionJson = actions;
        rule.definition.scope = scope;
        rule.definition.scopeId = scopeId;
        qint64 id = 0;
        test::StorageFixture::check(storage::RuleRepository(context.db).insert(rule, &id));
        return id;
    });
}

QString titleContains(const QString& word) {
    return QStringLiteral(R"({"version":1,"field":"title","op":"contains","value":"%1"})").arg(word);
}

QString actions(const QString& list) {
    return QStringLiteral(R"({"version":1,"actions":[%1]})").arg(list);
}

}  // namespace

TEST_CASE("Ingest stores sanitized articles and the feed's metadata, then calls sinks in order",
          "[ingest_pipeline]") {
    test::StorageFixture fixture;
    services::IngestPipeline pipeline(fixture.engine(), nullptr);
    QStringList order;
    RecordingSink first(&order, QStringLiteral("first"));
    RecordingSink second(&order, QStringLiteral("second"));
    pipeline.addSink(&first);
    pipeline.addSink(&second);
    pipeline.addSink(&first);  // Added once only.
    pipeline.addSink(nullptr);
    // The articles are committed by the time a sink hears about them.
    int visibleInSink = -1;
    first.onCommit = [&](const PostIngestEvent&) {
        visibleInSink = scalar(fixture, QStringLiteral("SELECT COUNT(*) FROM article")).toInt();
    };

    const qint64 feedId = fixture.addFeed(test::feedNamed(QStringLiteral("a")));
    const QByteArray body = rss(
        item("new", "Newest", "<p>Two words</p><script>alert(1)</script>",
             "Tue, 02 Jun 2026 10:00:00 GMT") +
        item("old", "Oldest", "<p onclick=\"x()\">Older text</p>"));
    const IngestOutcome outcome = finished(pipeline.ingest(jobFor(fixture.feed(feedId), body)));

    REQUIRE(outcome.ok);
    CHECK(outcome.error.isEmpty());
    CHECK(order == QStringList{QStringLiteral("first"), QStringLiteral("second")});
    CHECK(visibleInSink == 2);
    REQUIRE(first.events.size() == 1);
    CHECK(first.events[0].feedId == feedId);
    CHECK(first.events[0].firstImport);
    CHECK(first.events[0].insertedIds.size() == 2);
    CHECK(first.events[0].updatedIds.isEmpty());
    // Oldest first, so ids rise with the date.
    CHECK(column(fixture, QStringLiteral("SELECT guid FROM article ORDER BY id")) ==
          QStringList{QStringLiteral("old"), QStringLiteral("new")});
    const QString html = column(fixture, QStringLiteral("SELECT content_html FROM article"))
                             .join(QLatin1Char(' '));
    CHECK_FALSE(html.contains(QStringLiteral("script")));
    CHECK_FALSE(html.contains(QStringLiteral("onclick")));
    CHECK(scalar(fixture, QStringLiteral("SELECT word_count FROM article WHERE guid='new'")) ==
          QStringLiteral("2"));

    const Feed feed = fixture.feed(feedId);
    CHECK(feed.title == QStringLiteral("Parsed title"));
    CHECK(feed.etag == QStringLiteral("\"v1\""));
    CHECK(feed.ttlMinutes == 45);
    CHECK(feed.lastSuccessAt == kNow);
    CHECK(scalar(fixture, QStringLiteral("SELECT item_count FROM fetch_log")) ==
          QStringLiteral("2"));
}

TEST_CASE("Ingest reports only real changes: unchanged, updated and new items", "[ingest_pipeline]") {
    test::StorageFixture fixture;
    services::IngestPipeline pipeline(fixture.engine(), nullptr);
    RecordingSink sink;
    pipeline.addSink(&sink);
    const qint64 feedId = fixture.addFeed(test::feedNamed(QStringLiteral("a")));
    const QByteArray body = rss(item("one", "Title", "<p>Text</p>"));

    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(feedId), body))).ok);
    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(feedId), body, kNow + 60))).ok);
    CHECK(sink.events.size() == 1);  // Nothing changed, nobody is called.
    CHECK(scalar(fixture, QStringLiteral("SELECT COUNT(*) FROM fetch_log")) ==
          QStringLiteral("2"));

    const QByteArray edited = rss(item("one", "Title, corrected", "<p>Text</p>") +
                                  item("two", "Another", "<p>More</p>"));
    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(feedId), edited, kNow + 120))).ok);
    REQUIRE(sink.events.size() == 2);
    CHECK_FALSE(sink.events[1].firstImport);
    CHECK(sink.events[1].insertedIds.size() == 1);
    CHECK(sink.events[1].updatedIds == sink.events[0].insertedIds);
    CHECK(scalar(fixture, QStringLiteral("SELECT title FROM article WHERE guid='one'")) ==
          QStringLiteral("Title, corrected"));
}

TEST_CASE("Ingest gives the same story one duplicate hash across feeds, and dates undated items",
          "[ingest_pipeline]") {
    test::StorageFixture fixture;
    services::IngestPipeline pipeline(fixture.engine(), nullptr);
    const qint64 a = fixture.addFeed(test::feedNamed(QStringLiteral("a")));
    const qint64 b = fixture.addFeed(test::feedNamed(QStringLiteral("b")));

    // The same story with different markup, and two picture posts that share only their title.
    const QByteArray first = rss(item("a1", "Big news", "<p>The same words here.</p>", "") +
                                 item("p1", "Photo of the day", "<img src=\"/1.jpg\">"));
    const QByteArray second = rss(item("b1", "Big news", "<div><b>The same</b> words here.</div>") +
                                  item("p2", "Photo of the day", "<img src=\"/2.jpg\">"));
    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(a), first))).ok);
    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(b), second))).ok);

    const auto hash = [&](const char* guid) {
        return scalar(fixture, QStringLiteral("SELECT hash FROM article WHERE guid='%1'")
                                   .arg(QLatin1String(guid)));
    };
    CHECK_FALSE(hash("a1").isEmpty());
    CHECK(hash("a1") == hash("b1"));
    CHECK(hash("p1") != hash("p2"));
    CHECK(scalar(fixture, QStringLiteral("SELECT published_at FROM article WHERE guid='a1'")) ==
          QString::number(kNow));
}

TEST_CASE("Ingest applies rules and feed tags to new articles only", "[ingest_pipeline]") {
    test::StorageFixture fixture;
    QStringList delivered;
    services::IngestPipeline pipeline(
        fixture.engine(), nullptr,
        [&delivered](storage::Database&, const QString& key, qint64, qint64)
            -> std::optional<storage::StorageError> {
            delivered.append(key);
            return std::nullopt;
        });
    RecordingSink sink;
    pipeline.addSink(&sink);
    QSignalSpy matched(&pipeline, &services::IngestPipeline::rulesMatched);

    const qint64 feedId = fixture.addFeed(test::feedNamed(QStringLiteral("a")));
    test::execute(fixture, QStringLiteral("INSERT INTO tag(id,name) VALUES(1,'feed')"));
    test::execute(fixture, QStringLiteral("INSERT INTO feed_tag(feed_id,tag_id) VALUES(%1,1)")
                               .arg(feedId));
    addRule(fixture, titleContains(QStringLiteral("sale")),
            actions(QStringLiteral(R"({"type":"mark_read"},{"type":"hide"})")));
    addRule(fixture, titleContains(QStringLiteral("qt")),
            actions(QStringLiteral(R"({"type":"star"},{"type":"tag","arg":"Qt"},
                                     {"type":"notify"},{"type":"webhook","arg":"team"})")));

    const QByteArray initial = rss(item("back", "Qt back catalogue", "<p>x</p>"));
    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(feedId), initial))).ok);
    // A new subscription's back catalogue is never sent anywhere.
    CHECK(delivered.isEmpty());
    CHECK(scalar(fixture, QStringLiteral("SELECT is_starred FROM article")) == QStringLiteral("1"));

    const QByteArray next = rss(item("qt", "Qt 7 is out", "<p>y</p>") +
                                item("ad", "Big sale", "<p>z</p>") +
                                item("back", "Qt back catalogue, edited", "<p>x</p>"));
    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(feedId), next, kNow + 60))).ok);

    CHECK(delivered == QStringList{QStringLiteral("team")});
    REQUIRE(sink.events.size() == 2);
    const QString qtId = scalar(fixture, QStringLiteral("SELECT id FROM article WHERE guid='qt'"));
    CHECK(sink.events[1].ruleNotifyIds == QVector<qint64>{qtId.toLongLong()});
    CHECK(column(fixture, QStringLiteral(
                              "SELECT t.name FROM article_tag l JOIN tag t ON t.id=l.tag_id "
                              "WHERE l.article_id=%1 ORDER BY t.name COLLATE BINARY")
                              .arg(qtId)) ==
          QStringList{QStringLiteral("Qt"), QStringLiteral("feed")});
    CHECK(column(fixture, QStringLiteral("SELECT is_read||','||is_hidden FROM article "
                                         "WHERE guid='ad'")) ==
          QStringList{QStringLiteral("1,1")});
    REQUIRE(matched.size() == 2);
    CHECK(matched.at(1).at(0).toLongLong() == feedId);
    const auto byRule = matched.at(1).at(1).value<QHash<qint64, int>>();
    CHECK(byRule.size() == 2);
}

TEST_CASE("Ingest honours a rule's folder scope through parent folders", "[ingest_pipeline]") {
    test::StorageFixture fixture;
    services::IngestPipeline pipeline(fixture.engine(), nullptr);
    test::execute(fixture, QStringLiteral(
                               "INSERT INTO folder(id,parent_id,name,position,created_at) "
                               "VALUES(1,NULL,'top',0,1),(2,1,'sub',0,1),(3,NULL,'other',1,1)"));
    Feed inside = test::feedNamed(QStringLiteral("inside"));
    inside.folderId = 2;
    Feed outside = test::feedNamed(QStringLiteral("outside"));
    outside.folderId = 3;
    const qint64 in = fixture.addFeed(inside);
    const qint64 out = fixture.addFeed(outside);
    addRule(fixture, titleContains(QStringLiteral("x")),
            actions(QStringLiteral(R"({"type":"star"})")), core::RuleScope::Folder, 1);

    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(in), rss(item("i", "x", "a"))))).ok);
    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(out), rss(item("o", "x", "a"))))).ok);
    CHECK(column(fixture, QStringLiteral("SELECT guid FROM article WHERE is_starred=1")) ==
          QStringList{QStringLiteral("i")});
}

TEST_CASE("Ingest of a body that is not a feed fails and writes nothing", "[ingest_pipeline]") {
    test::StorageFixture fixture;
    services::IngestPipeline pipeline(fixture.engine(), nullptr);
    RecordingSink sink;
    pipeline.addSink(&sink);
    const qint64 feedId = fixture.addFeed(test::feedNamed(QStringLiteral("a")));

    for (const QByteArray& body : {QByteArray("<html><body>Sign in</body></html>"), QByteArray(),
                                   QByteArray("\x00\x01\x02", 3)}) {
        const IngestOutcome outcome =
            finished(pipeline.ingest(jobFor(fixture.feed(feedId), body)));
        CHECK_FALSE(outcome.ok);
        CHECK_FALSE(outcome.error.isEmpty());
    }
    CHECK(sink.events.isEmpty());
    CHECK(scalar(fixture, QStringLiteral("SELECT COUNT(*) FROM article")) == QStringLiteral("0"));
    CHECK(scalar(fixture, QStringLiteral("SELECT COUNT(*) FROM fetch_log")) == QStringLiteral("0"));
    CHECK(fixture.feed(feedId).lastSuccessAt == 0);
}

TEST_CASE("Ingest rolls everything back when a delivery cannot be queued", "[ingest_pipeline]") {
    test::StorageFixture fixture;
    services::IngestPipeline pipeline(
        fixture.engine(), nullptr,
        [](storage::Database&, const QString&, qint64,
           qint64) -> std::optional<storage::StorageError> {
            return storage::StorageError{storage::StorageErrorCode::Statement,
                                         QStringLiteral("no room"), QStringLiteral("test")};
        });
    RecordingSink sink;
    pipeline.addSink(&sink);
    Feed subscribed = test::feedNamed(QStringLiteral("a"));
    subscribed.lastSuccessAt = kNow - 100;
    const qint64 feedId = fixture.addFeed(subscribed);
    test::execute(fixture, QStringLiteral("UPDATE feed SET last_success_at=%1").arg(kNow - 100));
    addRule(fixture, titleContains(QStringLiteral("x")),
            actions(QStringLiteral(R"({"type":"webhook","arg":"team"})")));

    const IngestOutcome outcome = finished(pipeline.ingest(
        jobFor(fixture.feed(feedId), rss(item("plain", "a", "1") + item("hit", "x", "2")))));
    CHECK_FALSE(outcome.ok);
    CHECK_FALSE(outcome.error.isEmpty());
    CHECK(sink.events.isEmpty());
    CHECK(scalar(fixture, QStringLiteral("SELECT COUNT(*) FROM article")) == QStringLiteral("0"));
    CHECK(scalar(fixture, QStringLiteral("SELECT COUNT(*) FROM fetch_log")) == QStringLiteral("0"));
}

TEST_CASE("Ingest of an already parsed feed stores the adapter's progress with the articles",
          "[ingest_pipeline]") {
    test::StorageFixture fixture;
    services::IngestPipeline pipeline(fixture.engine(), nullptr);
    const qint64 feedId = fixture.addFeed(test::feedNamed(QStringLiteral("a")));
    services::ParsedIngestJob job;
    job.job = jobFor(fixture.feed(feedId), QByteArray("not read"));
    ParsedItem parsed;
    parsed.guid = QStringLiteral("p1");
    parsed.summary = QStringLiteral("a <b> & c");
    job.parsed.items = {parsed};
    job.sourceConfigJson = QStringLiteral(R"({"lastUid":7})");

    REQUIRE(finished(pipeline.ingestParsed(job)).ok);
    CHECK(fixture.feed(feedId).sourceConfigJson == QStringLiteral(R"({"lastUid":7})"));
    // A plain-text summary stays text and is not read as markup.
    CHECK(scalar(fixture, QStringLiteral("SELECT content_text FROM article")) ==
          QStringLiteral("a <b> & c"));
}

TEST_CASE("Ingest sinks can be removed, also from inside a call", "[ingest_pipeline]") {
    test::StorageFixture fixture;
    services::IngestPipeline pipeline(fixture.engine(), nullptr);
    RecordingSink remover;
    RecordingSink removed;
    remover.onCommit = [&](const PostIngestEvent&) {
        pipeline.removeSink(&removed);
        pipeline.removeSink(&remover);
    };
    pipeline.addSink(&remover);
    pipeline.addSink(&removed);
    const qint64 feedId = fixture.addFeed(test::feedNamed(QStringLiteral("a")));

    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(feedId), rss(item("1", "a", "b"))))).ok);
    REQUIRE(finished(pipeline.ingest(jobFor(fixture.feed(feedId), rss(item("2", "c", "d"))))).ok);
    CHECK(remover.events.size() == 1);
    CHECK(removed.events.isEmpty());
}

TEST_CASE("Late rule actions change stored articles and notify only for ids that exist",
          "[ingest_pipeline]") {
    test::StorageFixture fixture;
    QVector<qint64> delivered;
    services::IngestPipeline pipeline(
        fixture.engine(), nullptr,
        [&delivered](storage::Database&, const QString&, qint64 id,
                     qint64) -> std::optional<storage::StorageError> {
            delivered.append(id);
            return std::nullopt;
        });
    RecordingSink sink;
    pipeline.addSink(&sink);
    const qint64 feedId = fixture.addFeed(test::feedNamed(QStringLiteral("a")));
    const qint64 id = test::addArticle(fixture, feedId,
                                       test::article(QStringLiteral("g"), QStringLiteral("t")));

    core::RuleOutcome outcome;
    outcome.star = true;
    outcome.notify = true;
    outcome.tagsToAdd.insert(QStringLiteral("late"));
    outcome.webhookTargetKeys = {QStringLiteral("team")};
    const QVector<qint64> applied =
        finished(pipeline.applyRuleOutcome({id, id, id + 100}, outcome)).value();

    CHECK(applied == QVector<qint64>{id});
    CHECK(delivered == QVector<qint64>{id});
    CHECK(sink.events.isEmpty());  // Never a second "committed".
    REQUIRE(sink.late.size() == 1);
    CHECK(sink.late[0] == QVector<qint64>{id});
    CHECK(scalar(fixture, QStringLiteral("SELECT is_starred FROM article")) == QStringLiteral("1"));
    CHECK(scalar(fixture, QStringLiteral("SELECT name FROM tag")) == QStringLiteral("late"));

    CHECK(finished(pipeline.applyRuleOutcome({id + 100}, outcome)).value().isEmpty());
    CHECK(sink.late.size() == 1);
}

TEST_CASE("An ingest that loses its pipeline is canceled and stores all or nothing",
          "[ingest_pipeline]") {
    test::StorageFixture fixture;
    const qint64 feedId = fixture.addFeed(test::feedNamed(QStringLiteral("a")));
    QFuture<IngestOutcome> future;
    {
        services::IngestPipeline pipeline(fixture.engine(), nullptr);
        future = pipeline.ingest(jobFor(fixture.feed(feedId), rss(item("1", "a", "b"))));
    }
    REQUIRE(test::waitFor([&] { return future.isFinished(); }, 10'000 * test::kTimeScale));
    CHECK(future.resultCount() == 0);
    CHECK(scalar(fixture, QStringLiteral("SELECT COUNT(*) FROM article")) == QStringLiteral("0"));
}

}  // namespace tide
