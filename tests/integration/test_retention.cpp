// 08 §4 test 6 — retention honours the protection rules, 0 = unlimited, D-014's limit counting
// and bounded per-batch emission (02 §6.1).
//
// Everything goes through StorageEngine: the service and the repositories run on the storage
// thread, and no test names a sqlite3 type or links SQLite3 (T1.3 correction 2).
#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QEventLoop>
#include <QFuture>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QVector>

#include <chrono>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "core/hash.h"
#include "core/types.h"
#include "services/retention_service.h"
#include "storage/database.h"
#include "storage/migration_runner.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/storage_engine.h"
#include "storage/storage_priority.h"

using tide::ArticleDetail;
using tide::ArticleListItem;
using tide::ArticleQuery;
using tide::KeysetCursor;
using tide::Scope;
using tide::services::RetentionPolicy;
using tide::services::RetentionPreview;
using tide::services::RetentionReport;
using tide::services::RetentionService;
using tide::storage::ArticleRepository;
using tide::storage::Database;
using tide::storage::FeedRepository;
using tide::storage::IngestArticle;
using tide::storage::MigrationRunner;
using tide::storage::PageFilter;
using tide::storage::StorageContext;
using tide::storage::StorageEngine;
using tide::storage::StorageError;
using tide::storage::StoragePriority;
using tide::storage::UpsertOutcome;

namespace {

constexpr qint64 kNow = 1800000000;  // A fixed instant so the 30-day window is exact.
constexpr qint64 kDay = 86400;
constexpr int kMaxPage = tide::storage::kMaxPageLimit;

QCoreApplication* testApplication() {
    if (QCoreApplication::instance() == nullptr) {
        static int argumentCount = 1;
        static char applicationName[] = "tide_tests";
        static char* arguments[] = {applicationName, nullptr};
        static QCoreApplication application(argumentCount, arguments);
        Q_UNUSED(application);
    }
    return QCoreApplication::instance();
}

std::string startDetail(const std::optional<StorageError>& error) {
    return error.has_value() ? error->message.toStdString() : std::string{"<started>"};
}

QString migratedDatabase(const QTemporaryDir& dir) {
    const QString path = dir.filePath(QStringLiteral("tide.db"));
    StorageError error;
    auto db = Database::open(path, &error);
    REQUIRE(db.has_value());
    const auto migrated = MigrationRunner(tide::storage::defaultMigrations()).run(*db);
    INFO(startDetail(migrated));
    REQUIRE(migrated == std::nullopt);
    REQUIRE(db->close() == std::nullopt);
    return path;
}

template <typename T>
bool waitFuture(const QFuture<T>& future, int timeoutMs = 20000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!future.isFinished()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

bool pumpUntil(const std::function<bool()>& done, int timeoutMs = 20000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

std::vector<qint64> idsOf(const QList<QVariant>& arguments) {
    REQUIRE(arguments.size() == 1);
    const QVector<qint64> ids = arguments.at(0).value<QVector<qint64>>();
    return std::vector<qint64>(ids.begin(), ids.end());
}

qint64 createFeed(StorageEngine& engine, const QString& key,
                  std::optional<int> retentionOverride = std::nullopt) {
    auto future = engine.submit(StoragePriority::Interactive,
                                [key, retentionOverride](StorageContext& context) {
                                    tide::Feed feed;
                                    feed.url = QStringLiteral("https://example.test/") + key;
                                    feed.urlKey = key;
                                    feed.title = QStringLiteral("Feed %1").arg(key);
                                    feed.retentionOverride = retentionOverride;
                                    feed.createdAt = kNow;
                                    feed.updatedAt = kNow;
                                    qint64 id = 0;
                                    if (auto error =
                                                FeedRepository(context.db).insert(feed, &id)) {
                                        throw std::runtime_error(
                                                error->message.toStdString());
                                    }
                                    return id;
                                });
    future.waitForFinished();
    return future.result();
}

struct ArticleSpec {
    qint64 publishedAt = 0;
    qint64 fetchedAt = 0;
    bool read = true;
    bool starred = false;
};

QVector<qint64> createArticles(StorageEngine& engine, qint64 feedId,
                               const QVector<ArticleSpec>& specs) {
    auto future = engine.submit(StoragePriority::Interactive,
                                [feedId, specs](StorageContext& context) {
                                    ArticleRepository articles(context.db);
                                    QVector<qint64> ids;
                                    ids.reserve(specs.size());
                                    for (qsizetype index = 0; index < specs.size(); ++index) {
                                        IngestArticle item;
                                        item.guid = QStringLiteral("guid-%1").arg(index);
                                        item.url = QStringLiteral("https://example.test/a/%1")
                                                           .arg(index);
                                        item.title =
                                                QStringLiteral("Title %1").arg(index);
                                        item.contentText =
                                                QStringLiteral("body token%1").arg(index);
                                        item.hash = tide::core::articleDuplicateHash(
                                                item.title, item.contentText);
                                        item.publishedAt = specs.at(index).publishedAt;
                                        UpsertOutcome outcome;
                                        if (auto error = articles.upsert(
                                                    feedId, item, specs.at(index).fetchedAt, 0,
                                                    &outcome)) {
                                            throw std::runtime_error(
                                                    error->message.toStdString());
                                        }
                                        if (specs.at(index).read) {
                                            if (auto error = articles.setRead(
                                                        outcome.id, true,
                                                        specs.at(index).fetchedAt)) {
                                                throw std::runtime_error(
                                                        error->message.toStdString());
                                            }
                                        }
                                        if (specs.at(index).starred) {
                                            if (auto error = articles.setStarred(
                                                        outcome.id, true)) {
                                                throw std::runtime_error(
                                                        error->message.toStdString());
                                            }
                                        }
                                        ids.append(outcome.id);
                                    }
                                    return ids;
                                });
    future.waitForFinished();
    return future.result();
}

int countFeed(StorageEngine& engine, qint64 feedId) {
    auto future = engine.submit(StoragePriority::Interactive,
                                [feedId](StorageContext& context) {
                                    ArticleRepository articles(context.db);
                                    ArticleQuery query;
                                    query.scope = Scope::feed(feedId);
                                    query.limit = kMaxPage;
                                    int total = 0;
                                    while (true) {
                                        QVector<ArticleListItem> rows;
                                        if (auto error = articles.page(query, PageFilter{},
                                                                       &rows)) {
                                            throw std::runtime_error(
                                                    error->message.toStdString());
                                        }
                                        total += static_cast<int>(rows.size());
                                        if (rows.size() < kMaxPage) {
                                            break;
                                        }
                                        const ArticleListItem& last = rows.constLast();
                                        query.cursor = KeysetCursor::forDate(last.publishedAt,
                                                                            last.id);
                                    }
                                    return total;
                                });
    future.waitForFinished();
    return future.result();
}

QVector<bool> articlesExist(StorageEngine& engine, const QVector<qint64>& ids) {
    auto future = engine.submit(StoragePriority::Interactive,
                                [ids](StorageContext& context) {
                                    ArticleRepository articles(context.db);
                                    QVector<bool> exists;
                                    exists.reserve(ids.size());
                                    for (const qint64 id : ids) {
                                        ArticleDetail detail;
                                        bool found = false;
                                        if (auto error = articles.detail(id, &detail, &found)) {
                                            throw std::runtime_error(
                                                    error->message.toStdString());
                                        }
                                        exists.append(found);
                                    }
                                    return exists;
                                });
    future.waitForFinished();
    return future.result();
}

std::optional<StorageError> integrityCheck(StorageEngine& engine) {
    auto future = engine.submit(StoragePriority::Interactive, [](StorageContext& context) {
        return context.db.integrityCheck();
    });
    future.waitForFinished();
    return future.result();
}

QVector<ArticleSpec> rows(int count, qint64 firstPublished, std::optional<int> starredBelow) {
    QVector<ArticleSpec> specs;
    specs.reserve(count);
    for (int index = 0; index < count; ++index) {
        ArticleSpec spec;
        // publishedAt descends with the index, so index 0 is the newest row.
        spec.publishedAt = firstPublished - index;
        spec.fetchedAt = kNow - 60 * kDay;
        spec.read = true;
        spec.starred = starredBelow.has_value() && index < starredBelow.value();
        specs.append(spec);
    }
    return specs;
}

RetentionPolicy policy(int perFeedDefault, int globalMax = 0) {
    RetentionPolicy result;
    result.perFeedDefault = perFeedDefault;
    result.globalMax = globalMax;
    result.protectUnreadDays = 30;
    result.nowEpoch = kNow;
    return result;
}

RetentionReport runRetention(StorageEngine& engine, const RetentionPolicy& retentionPolicy) {
    RetentionService service(engine);
    const QFuture<RetentionReport> future = service.run(retentionPolicy);
    REQUIRE(waitFuture(future));
    const RetentionReport report = future.result();
    INFO(report.error.toStdString());
    return report;
}

}  // namespace

TEST_CASE("test_retention_keeps_starred_and_windowed_unread_rows_and_prunes_the_oldest",
          "[retention]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    const qint64 feedId = createFeed(engine, QStringLiteral("k1"));

    // A: unread, fetched 29 days ago, published oldest -> protected by 02 §6.1 rule 2.
    // B: unread, fetched 31 days ago -> outside the window, eligible.
    // C: read -> eligible. D: read -> eligible.
    QVector<ArticleSpec> specs{
        ArticleSpec{kNow - 400, kNow - 29 * kDay, false, false},
        ArticleSpec{kNow - 300, kNow - 31 * kDay, false, false},
        ArticleSpec{kNow - 200, kNow - 5 * kDay, true, false},
        ArticleSpec{kNow - 100, kNow - kDay, true, false},
    };
    const QVector<qint64> ids = createArticles(engine, feedId, specs);
    REQUIRE(ids.size() == 4);
    REQUIRE(countFeed(engine, feedId) == 4);

    const RetentionReport report = runRetention(engine, policy(2));
    CHECK(report.error.isEmpty());
    CHECK(report.totalDeleted() == 2);
    CHECK(report.batches == 1);

    const QVector<bool> exists = articlesExist(engine, ids);
    // Total 4, limit 2: the two oldest eligible rows go, and A survives because it was fetched
    // inside the protection window even though its published_at is the oldest.
    CHECK(exists.at(0));
    CHECK(!exists.at(1));
    CHECK(!exists.at(2));
    CHECK(exists.at(3));
    CHECK(countFeed(engine, feedId) == 2);
    CHECK(integrityCheck(engine) == std::nullopt);
    engine.close();
}

TEST_CASE("test_retention_starred_row_with_old_publication_survives", "[retention]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    const qint64 feedId = createFeed(engine, QStringLiteral("k1"));
    // 08 §4 test 6 — published two years ago, fetched today: the star alone protects it.
    QVector<ArticleSpec> specs{
        ArticleSpec{kNow - 4 * 365 * kDay, kNow - 60 * kDay, true, false},
        ArticleSpec{kNow - 3 * 365 * kDay, kNow - 60 * kDay, true, false},
        ArticleSpec{kNow - 2 * 365 * kDay, kNow, true, true},
    };
    const QVector<qint64> ids = createArticles(engine, feedId, specs);

    const RetentionReport report = runRetention(engine, policy(1));
    CHECK(report.totalDeleted() == 2);
    const QVector<bool> exists = articlesExist(engine, ids);
    CHECK(!exists.at(0));
    CHECK(!exists.at(1));
    CHECK(exists.at(2));
    CHECK(countFeed(engine, feedId) == 1);
    engine.close();
}

TEST_CASE("test_retention_override_zero_keeps_every_row", "[retention]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    // 02 §6.1 — retention_override = 0 means unlimited, so even a per-feed default of 500
    // cannot prune this feed.
    // 600 rows against a 500 default: a feed that ignored the override would lose 100 rows, so
    // the assertion below cannot pass vacuously.
    const qint64 feedId = createFeed(engine, QStringLiteral("k1"), 0);
    const QVector<ArticleSpec> specs = rows(600, kNow - kDay, std::nullopt);
    createArticles(engine, feedId, specs);
    REQUIRE(countFeed(engine, feedId) == 600);

    const RetentionReport report = runRetention(engine, policy(500));
    CHECK(report.error.isEmpty());
    CHECK(report.totalDeleted() == 0);
    CHECK(report.feedsSkipped == 1);
    CHECK(countFeed(engine, feedId) == 600);
    engine.close();
}

TEST_CASE("test_retention_limit_counts_protected_rows_and_never_deletes_them", "[retention]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    // D-014 case 1: 600 rows, the newest 150 starred, limit 500 -> exactly 100 deleted. The
    // limit counts every surviving row of the feed, protected rows included.
    const qint64 feedId = createFeed(engine, QStringLiteral("k1"));
    const QVector<ArticleSpec> specs = rows(600, kNow - kDay, 150);
    const QVector<qint64> ids = createArticles(engine, feedId, specs);
    REQUIRE(ids.size() == 600);

    const RetentionReport first = runRetention(engine, policy(500));
    CHECK(first.error.isEmpty());
    CHECK(first.deletedPerFeed == 100);
    CHECK(first.totalDeleted() == 100);
    CHECK(first.batches == 1);
    CHECK(countFeed(engine, feedId) == 500);

    const QVector<bool> exists = articlesExist(engine, ids);
    for (int index = 0; index < 150; ++index) {
        CHECK(exists.at(index));  // starred rows survive regardless of age
    }
    for (int index = 150; index < 500; ++index) {
        CHECK(exists.at(index));
    }
    for (int index = 500; index < 600; ++index) {
        CHECK(!exists.at(index));  // the 100 oldest non-starred rows
    }

    // Running the pass again deletes nothing: retention is idempotent.
    const RetentionReport second = runRetention(engine, policy(500));
    CHECK(second.totalDeleted() == 0);
    CHECK(second.batches == 0);
    CHECK(countFeed(engine, feedId) == 500);
    CHECK(integrityCheck(engine) == std::nullopt);
    engine.close();
}

TEST_CASE("test_retention_protected_rows_beyond_the_limit_delete_nothing", "[retention]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    // D-014 case 2: 600 rows, the newest 550 starred (protected alone exceed 500) -> nothing is
    // deleted, because deleting the 50 eligible rows could not bring the feed under its limit.
    const qint64 feedId = createFeed(engine, QStringLiteral("k1"));
    createArticles(engine, feedId, rows(600, kNow - kDay, 550));

    RetentionService service(engine);
    const QFuture<RetentionPreview> preview = service.dryRun(policy(500));
    REQUIRE(waitFuture(preview));
    REQUIRE(preview.result().feeds.size() == 1);
    CHECK(preview.result().feeds.constFirst().candidateCount == 0);

    const RetentionReport report = runRetention(engine, policy(500));
    CHECK(report.error.isEmpty());
    CHECK(report.totalDeleted() == 0);
    CHECK(report.feedsSkipped == 1);
    CHECK(countFeed(engine, feedId) == 600);
    engine.close();
}

TEST_CASE("test_retention_global_cap_limits_the_total_row_count", "[retention]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    const qint64 first = createFeed(engine, QStringLiteral("k1"), 0);
    const qint64 second = createFeed(engine, QStringLiteral("k2"), 0);

    QVector<ArticleSpec> firstSpecs;
    QVector<ArticleSpec> secondSpecs;
    for (int index = 0; index < 5; ++index) {
        firstSpecs.append(ArticleSpec{1000 + index * 10, kNow - 60 * kDay, true, false});
        secondSpecs.append(ArticleSpec{1005 + index * 10, kNow - 60 * kDay, true, false});
    }
    const QVector<qint64> firstIds = createArticles(engine, first, firstSpecs);
    const QVector<qint64> secondIds = createArticles(engine, second, secondSpecs);

    // Feeds are unlimited per-feed (override 0); the global cap of 6 deletes the four oldest
    // eligible rows across both feeds.
    const RetentionReport report = runRetention(engine, policy(500, 6));
    CHECK(report.error.isEmpty());
    CHECK(report.totalDeleted() == 4);
    CHECK(report.deletedGlobal == 4);
    CHECK(report.deletedPerFeed == 0);
    CHECK(countFeed(engine, first) + countFeed(engine, second) == 6);

    const QVector<bool> firstExists = articlesExist(engine, firstIds);
    const QVector<bool> secondExists = articlesExist(engine, secondIds);
    // Published order across the two feeds is 1000, 1005, 1010, 1015, ... so the cap removes
    // the first two rows of each feed and keeps the rest.
    CHECK(!firstExists.at(0));
    CHECK(!firstExists.at(1));
    CHECK(firstExists.at(2));
    CHECK(firstExists.at(4));
    CHECK(!secondExists.at(0));
    CHECK(!secondExists.at(1));
    CHECK(secondExists.at(2));
    CHECK(secondExists.at(4));
    engine.close();
}

TEST_CASE("test_retention_emits_one_articles_removed_per_committed_batch", "[retention]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    QSignalSpy removedSpy(engine.storageSignals(), &tide::storage::StorageSignals::articlesRemoved);
    REQUIRE(removedSpy.isValid());

    // 600 rows, override 150 -> 450 deletions -> 200 + 200 + 50, three committed batches.
    const qint64 feedId = createFeed(engine, QStringLiteral("k1"), 150);
    createArticles(engine, feedId, rows(600, kNow - kDay, std::nullopt));

    const RetentionReport report = runRetention(engine, policy(500));
    CHECK(report.totalDeleted() == 450);
    CHECK(report.batches == 3);
    CHECK(countFeed(engine, feedId) == 150);

    REQUIRE(pumpUntil([&removedSpy] { return removedSpy.count() >= 3; }));
    REQUIRE(removedSpy.count() == 3);
    const std::size_t firstBatch = idsOf(removedSpy.at(0)).size();
    const std::size_t secondBatch = idsOf(removedSpy.at(1)).size();
    const std::size_t thirdBatch = idsOf(removedSpy.at(2)).size();
    CHECK(firstBatch == 200);
    CHECK(secondBatch == 200);
    CHECK(thirdBatch == 50);
    engine.close();
}

TEST_CASE("test_retention_run_on_a_never_started_engine_resolves_with_an_error",
          "[retention]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    // start() is never called: there is no storage thread to run the plan on.
    StorageEngine engine(dir.filePath(QStringLiteral("tide.db")));
    RetentionService service(engine);

    const QFuture<RetentionReport> future = service.run(policy(10));
    REQUIRE(waitFuture(future, 2000));
    const RetentionReport report = future.result();
    CHECK_FALSE(report.error.isEmpty());
    CHECK(report.error.contains(QStringLiteral("not accepting work")));
    CHECK(report.totalDeleted() == 0);
}

TEST_CASE("test_retention_dry_run_reports_candidates_without_deleting", "[retention]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    const qint64 feedId = createFeed(engine, QStringLiteral("k1"));
    createArticles(engine, feedId, rows(600, kNow - kDay, 150));

    RetentionService service(engine);
    const QFuture<RetentionPreview> future = service.dryRun(policy(500));
    REQUIRE(waitFuture(future));
    const RetentionPreview preview = future.result();
    CHECK(preview.error.isEmpty());
    REQUIRE(preview.feeds.size() == 1);
    CHECK(preview.feeds.constFirst().feedId == feedId);
    CHECK(preview.feeds.constFirst().candidateCount == 100);

    // A preview is a read: the rows are still there.
    CHECK(countFeed(engine, feedId) == 600);
    engine.close();
}

TEST_CASE("test_retention_dry_run_reports_the_global_cap_as_well", "[retention]") {
    // The preferences preview has to show both passes (02 §6.1); reporting only per-feed
    // candidates would promise the user a number the run then exceeds.
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    const qint64 first = createFeed(engine, QStringLiteral("k1"), 0);
    const qint64 second = createFeed(engine, QStringLiteral("k2"), 0);
    createArticles(engine, first, rows(4, kNow - kDay, std::nullopt));
    createArticles(engine, second, rows(4, kNow - kDay, std::nullopt));

    RetentionService service(engine);
    const QFuture<RetentionPreview> future = service.dryRun(policy(500, 6));
    REQUIRE(waitFuture(future));
    const RetentionPreview preview = future.result();
    CHECK(preview.error.isEmpty());
    CHECK(preview.feeds.size() == 2);
    CHECK(preview.feeds.at(0).candidateCount == 0);
    CHECK(preview.globalCandidateCount == 2);
    CHECK(countFeed(engine, first) + countFeed(engine, second) == 8);
    engine.close();
}

TEST_CASE("test_retention_dry_run_global_count_counts_rows_the_per_feed_pass_leaves",
          "[retention]") {
    // run() prunes per feed and then re-counts for the global cap. A preview that summed the raw
    // totals would report 6 here (10 rows against a cap of 4) while the run deletes nothing more:
    // 2 rows survive per feed, exactly the cap.
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    const qint64 first = createFeed(engine, QStringLiteral("k1"));
    const qint64 second = createFeed(engine, QStringLiteral("k2"));
    createArticles(engine, first, rows(5, kNow - kDay, std::nullopt));
    createArticles(engine, second, rows(5, kNow - kDay, std::nullopt));

    RetentionService service(engine);
    const QFuture<RetentionPreview> future = service.dryRun(policy(2, 4));
    REQUIRE(waitFuture(future));
    const RetentionPreview preview = future.result();
    CHECK(preview.error.isEmpty());
    REQUIRE(preview.feeds.size() == 2);
    CHECK(preview.feeds.at(0).candidateCount == 3);
    CHECK(preview.feeds.at(1).candidateCount == 3);
    CHECK(preview.globalCandidateCount == 0);
    engine.close();
}
