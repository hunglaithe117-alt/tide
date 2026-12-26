// SidebarModel, SidebarDelegate, SidebarDialogs, and SidebarView tests covering:
//   - T4.2: 4-section tree, QAbstractItemModelTester invariants, 100-feed load performance & SQL
//           parity, incremental unread deltas, feed delete, error/disabled badges, icons, midnight
//           rollover with injected clock, and scope selection.
//   - T5.1: Nested folders, restart persistence, cycle & depth > 32 rejection with zero DB writes,
//           contiguous drag/drop position resequencing (folders and feeds), folder delete cascade
//           + rule impact text, recursive folder scope query, subtree unread count bubbling, and
//           context menus.
//   - T5.2: Case-insensitive/NFKC tags, color validation, unread counts, article drop onto tag,
//           tag delete cascade, and feed_tag persistence + cascade.
//   - T5.3: Saved searches section ordering, persistence, selection, edit, reorder, and delete.
#include <catch2/catch_test_macros.hpp>

#include <QAbstractItemModelTester>
#include <QAction>
#include <QBuffer>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QImage>
#include <QMenu>
#include <QMimeData>
#include <QPixmap>
#include <QSignalSpy>
#include <QTest>
#include <QTimeZone>

#include <atomic>
#include <memory>

#include "support/sanitizer.h"
#include "core/hash.h"
#include "core/rule_compiler.h"
#include "core/types.h"
#include "services/article_actions.h"
#include "services/library.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/ingest.h"
#include "storage/repositories/library_repository.h"
#include "storage/repositories/rule_repository.h"
#include "storage/repositories/saved_search_repository.h"
#include "storage/repositories/tag_repository.h"
#include "storage/repositories/transaction.h"
#include "support/storage_fixture.h"
#include "ui/app_context.h"
#include "ui/sidebar/sidebar_delegate.h"
#include "ui/sidebar/sidebar_dialogs.h"
#include "ui/sidebar/sidebar_model.h"
#include "ui/sidebar/sidebar_view.h"
#include "ui/theme.h"

using namespace tide;
using tide::ui::SidebarDelegate;
using tide::ui::SidebarModel;
using tide::ui::SidebarView;

namespace {

// 2025-06-15 12:00:00 UTC.
constexpr qint64 kBaseNow = 1'749'988'800;

Feed makeFeed(const QString& url, const QString& title,
              std::optional<qint64> folderId = std::nullopt) {
    Feed f;
    f.url = url;
    f.title = title;
    f.folderId = folderId;
    return f;
}

QByteArray makeTestPngBytes(QColor color = Qt::blue) {
    QImage img(16, 16, QImage::Format_ARGB32);
    img.fill(color);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    REQUIRE(img.save(&buffer, "PNG"));
    return bytes;
}

template <typename Predicate>
bool waitForCondition(Predicate&& predicate, int timeoutMs = 5000) {
    return QTest::qWaitFor(std::forward<Predicate>(predicate), timeoutMs);
}

template <typename T>
T awaitFuture(QFuture<T> future) {
    REQUIRE(waitForCondition([&] { return future.isFinished(); }));
    return future.result();
}

QVector<qint64> insertArticles(test::StorageFixture& fixture, qint64 feedId, const QString& prefix,
                               int count, qint64 publishedBase = kBaseNow,
                               bool emitDelta = true) {
    return fixture.run([&](storage::StorageContext& ctx) {
        storage::IngestRequest req;
        req.feedId = feedId;
        req.fetchedAt = publishedBase;
        req.items.reserve(count);
        for (int i = 0; i < count; ++i) {
            storage::IngestArticle item;
            item.guid = QStringLiteral("%1-%2").arg(prefix).arg(i);
            item.url = QStringLiteral("https://example.test/%1/%2").arg(prefix).arg(i);
            item.title = QStringLiteral("%1 article %2").arg(prefix).arg(i);
            item.contentText = QStringLiteral("content %1 %2").arg(prefix).arg(i);
            item.hash = core::articleDuplicateHash(item.title, item.contentText);
            item.publishedAt = publishedBase - i;
            req.items.append(item);
        }
        IngestDelta delta;
        fixture.check(storage::IngestTransaction(ctx.db).ingest(req, &delta));
        if (emitDelta && !delta.insertedIds.isEmpty()) {
            ctx.deltas.inserted(delta.insertedIds);
        }
        return delta.insertedIds;
    });
}

void markArticlesRead(test::StorageFixture& fixture, const QVector<qint64>& ids, bool isRead) {
    fixture.run([&](storage::StorageContext& ctx) {
        storage::Transaction tx(ctx.db, "test mark read");
        fixture.check(tx.failure());
        storage::ArticleRepository repo(ctx.db);
        for (const qint64 id : ids) {
            fixture.check(repo.setRead(id, isRead, isRead ? kBaseNow : 0));
        }
        fixture.check(tx.commit());
        ctx.deltas.updated(ids);
        return 0;
    });
}

void starArticle(test::StorageFixture& fixture, qint64 articleId, bool starred) {
    fixture.run([&](storage::StorageContext& ctx) {
        fixture.check(storage::ArticleRepository(ctx.db).setStarred(articleId, starred));
        ctx.deltas.updated({articleId});
        return 0;
    });
}

void removeArticles(test::StorageFixture& fixture, const QVector<qint64>& ids) {
    fixture.run([&](storage::StorageContext& ctx) {
        storage::Transaction tx(ctx.db, "test remove articles");
        fixture.check(tx.failure());
        storage::ArticleRepository repo(ctx.db);
        for (const qint64 id : ids) fixture.check(repo.remove(id));
        fixture.check(tx.commit());
        ctx.deltas.removed(ids);
        return 0;
    });
}

QHash<qint64, int> querySqlUnreadByFeed(test::StorageFixture& fixture) {
    return fixture.run([&](storage::StorageContext& ctx) {
        QHash<qint64, int> counts;
        fixture.check(storage::ArticleRepository(ctx.db).unreadCounts(&counts));
        return counts;
    });
}

QVector<Folder> listFoldersSql(test::StorageFixture& fixture) {
    return fixture.run([&](storage::StorageContext& ctx) {
        QVector<Folder> folders;
        fixture.check(storage::FolderRepository(ctx.db).list(&folders));
        return folders;
    });
}

QVector<Feed> listFeedsSql(test::StorageFixture& fixture) {
    return fixture.run([&](storage::StorageContext& ctx) {
        QVector<Feed> feeds;
        fixture.check(storage::FeedRepository(ctx.db).list(&feeds));
        return feeds;
    });
}

QStringList menuActionTexts(const QMenu& menu) {
    QStringList texts;
    for (const QAction* action : menu.actions()) {
        if (!action->isSeparator()) texts.append(action->text());
    }
    return texts;
}

}  // namespace

// ============================================================================
// T4.2 — Four-section tree, QAbstractItemModelTester, deltas, icons, midnight
// ============================================================================

TEST_CASE("SidebarModel exposes four sections and passes QAbstractItemModelTester",
          "[sidebar_model]") {
    test::StorageFixture fixture;
    SidebarModel model(fixture.engine());
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::Fatal);

    REQUIRE(waitForCondition([&] { return model.isLoaded(); }));

    REQUIRE(model.rowCount() == 4);
    CHECK(model.data(model.indexForSection(SidebarModel::Section::SmartViews)).toString()
          == QStringLiteral("Smart Views"));
    CHECK(model.data(model.indexForSection(SidebarModel::Section::SavedSearches)).toString()
          == QStringLiteral("Saved Searches"));
    CHECK(model.data(model.indexForSection(SidebarModel::Section::Folders)).toString()
          == QStringLiteral("Folders"));
    CHECK(model.data(model.indexForSection(SidebarModel::Section::Tags)).toString()
          == QStringLiteral("Tags"));

    const QModelIndex smartViews = model.indexForSection(SidebarModel::Section::SmartViews);
    REQUIRE(model.rowCount(smartViews) == 6);
    CHECK(model.rowCount(model.indexForSection(SidebarModel::Section::SavedSearches)) == 0);
    CHECK(model.rowCount(model.indexForSection(SidebarModel::Section::Folders)) == 0);
    CHECK(model.rowCount(model.indexForSection(SidebarModel::Section::Tags)) == 0);

    // Scope selection emits exact Scope for each Smart View.
    QVector<Scope> emittedScopes;
    QVector<SidebarModel::SmartView> emittedSpecial;
    QObject::connect(&model, &SidebarModel::scopeSelected,
                     [&](const Scope& scope) { emittedScopes.append(scope); });
    QObject::connect(&model, &SidebarModel::specialViewSelected,
                     [&](SidebarModel::SmartView view) { emittedSpecial.append(view); });

    model.selectIndex(model.indexForSmartView(SidebarModel::SmartView::All));
    REQUIRE(emittedScopes.size() == 1);
    CHECK(emittedScopes.takeFirst().kind == Scope::Kind::All);

    model.selectIndex(model.indexForSmartView(SidebarModel::SmartView::Unread));
    REQUIRE(emittedScopes.size() == 1);
    CHECK(emittedScopes.takeFirst().kind == Scope::Kind::Unread);

    model.selectIndex(model.indexForSmartView(SidebarModel::SmartView::Today));
    REQUIRE(emittedScopes.size() == 1);
    CHECK(emittedScopes.takeFirst().kind == Scope::Kind::Today);

    model.selectIndex(model.indexForSmartView(SidebarModel::SmartView::Starred));
    REQUIRE(emittedScopes.size() == 1);
    CHECK(emittedScopes.takeFirst().kind == Scope::Kind::Starred);

    model.selectIndex(model.indexForSmartView(SidebarModel::SmartView::Briefing));
    REQUIRE(emittedSpecial.size() == 1);
    CHECK(emittedSpecial.takeFirst() == SidebarModel::SmartView::Briefing);
    REQUIRE(emittedScopes.size() == 1);
    CHECK(emittedScopes.takeFirst().kind == Scope::Kind::Digest);

    model.selectIndex(model.indexForSmartView(SidebarModel::SmartView::Dashboard));
    REQUIRE(emittedSpecial.size() == 1);
    CHECK(emittedSpecial.takeFirst() == SidebarModel::SmartView::Dashboard);
    CHECK(emittedScopes.isEmpty());
}

TEST_CASE("SidebarModel loads 100 feeds matching SQL unread counts", "[sidebar_model]") {
    test::StorageFixture fixture;
    QVector<qint64> feedIds;
    feedIds.reserve(100);
    fixture.run([&](storage::StorageContext& ctx) {
        storage::Transaction tx(ctx.db, "seed 100 feeds");
        fixture.check(tx.failure());
        storage::FeedRepository feeds(ctx.db);
        for (int i = 0; i < 100; ++i) {
            Feed f;
            f.url = QStringLiteral("https://feed%1.example.test/rss.xml").arg(i);
            f.urlKey = QStringLiteral("feed%1.example.test/rss.xml").arg(i);
            f.title = QStringLiteral("Feed %1").arg(i, 3, 10, QLatin1Char('0'));
            f.position = i;
            f.createdAt = kBaseNow;
            f.updatedAt = kBaseNow;
            qint64 id = 0;
            fixture.check(feeds.insert(f, &id));
            feedIds.append(id);
        }
        fixture.check(tx.commit());
        return 0;
    });

    // Insert varying unread counts across feeds.
    for (int i = 0; i < 10; ++i) {
        insertArticles(fixture, feedIds.at(i), QStringLiteral("seed-%1").arg(i), i + 1, kBaseNow,
                       /*emitDelta=*/false);
    }

    const QHash<qint64, int> sqlCounts = querySqlUnreadByFeed(fixture);
    int expectedTotal = 0;
    for (auto it = sqlCounts.constBegin(); it != sqlCounts.constEnd(); ++it) {
        expectedTotal += it.value();
    }
    REQUIRE(expectedTotal == 55);

    QElapsedTimer timer;
    timer.start();
    SidebarModel model(fixture.engine());
    REQUIRE(waitForCondition([&] { return model.isLoaded(); }));
    const qint64 elapsedMs = timer.elapsed();
    INFO("100-feed load took " << elapsedMs << " ms");

    const QModelIndex foldersSection = model.indexForSection(SidebarModel::Section::Folders);
    REQUIRE(model.rowCount(foldersSection) == 100);
    CHECK(model.totalUnread() == expectedTotal);
    CHECK(model.data(model.indexForSmartView(SidebarModel::SmartView::All),
                     SidebarModel::UnreadCountRole)
              .toInt()
          == expectedTotal);
    CHECK(model.data(model.indexForSmartView(SidebarModel::SmartView::Unread),
                     SidebarModel::UnreadCountRole)
              .toInt()
          == expectedTotal);

    for (const qint64 id : feedIds) {
        const QModelIndex idx = model.indexForFeed(id);
        REQUIRE(idx.isValid());
        CHECK(model.data(idx, SidebarModel::UnreadCountRole).toInt() == sqlCounts.value(id, 0));
    }
    // Budget from T4.2: 100 feeds load quickly offscreen (generous headroom for Debug builds).
    CHECK(elapsedMs < 500 * test::kTimeScale);
}

TEST_CASE("SidebarModel updates unread counts incrementally on insert, read, star, and feed delete",
          "[sidebar_model]") {
    test::StorageFixture fixture;
    const qint64 feedA =
        fixture.addFeed(makeFeed(QStringLiteral("https://a.example.test/rss"),
                                 QStringLiteral("Feed A")));
    const qint64 feedB =
        fixture.addFeed(makeFeed(QStringLiteral("https://b.example.test/rss"),
                                 QStringLiteral("Feed B")));

    SidebarModel model(fixture.engine());
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::Fatal);
    REQUIRE(waitForCondition([&] { return model.isLoaded(); }));

    QSignalSpy resetSpy(&model, &QAbstractItemModel::modelAboutToBeReset);
    QSignalSpy removedSpy(&model, &QAbstractItemModel::rowsRemoved);

    // (b) Ingest 5 articles into feedA -> increments feedA, All, and Unread by 5 without reload.
    const QVector<qint64> aIds = insertArticles(fixture, feedA, QStringLiteral("a"), 5);
    REQUIRE(waitForCondition([&] { return model.unreadForFeed(feedA) == 5; }));
    CHECK(model.totalUnread() == 5);
    CHECK(model.data(model.indexForSmartView(SidebarModel::SmartView::All),
                     SidebarModel::UnreadCountRole)
              .toInt()
          == 5);
    CHECK(model.data(model.indexForSmartView(SidebarModel::SmartView::Unread),
                     SidebarModel::UnreadCountRole)
              .toInt()
          == 5);
    CHECK(resetSpy.isEmpty());

    // Also ingest 2 into feedB.
    insertArticles(fixture, feedB, QStringLiteral("b"), 2);
    REQUIRE(waitForCondition([&] { return model.totalUnread() == 7; }));
    CHECK(model.unreadForFeed(feedB) == 2);

    // (c) Mark 3 read -> decrements feedA and totals by 3 exactly.
    markArticlesRead(fixture, aIds.mid(0, 3), true);
    REQUIRE(waitForCondition([&] { return model.unreadForFeed(feedA) == 2; }));
    CHECK(model.totalUnread() == 4);
    CHECK(model.unreadForFeed(feedA) == querySqlUnreadByFeed(fixture).value(feedA, 0));
    CHECK(resetSpy.isEmpty());

    // Star 1 article -> Starred count updates without reload.
    starArticle(fixture, aIds.at(0), true);
    REQUIRE(waitForCondition([&] { return model.starredCount() == 1; }));
    CHECK(model.data(model.indexForSmartView(SidebarModel::SmartView::Starred),
                     SidebarModel::UnreadCountRole)
              .toInt()
          == 1);
    CHECK(resetSpy.isEmpty());

    // Removing an unread article via articlesRemoved decrements counts without reload.
    removeArticles(fixture, {aIds.at(3)});
    REQUIRE(waitForCondition([&] { return model.unreadForFeed(feedA) == 1; }));
    CHECK(model.totalUnread() == 3);
    CHECK(model.unreadForFeed(feedA) == querySqlUnreadByFeed(fixture).value(feedA, 0));
    CHECK(resetSpy.isEmpty());

    // (d) Delete feedA -> removes the row and subtracts its remaining 1 unread article.
    const auto rm = awaitFuture(model.library().removeFeed(feedA));
    REQUIRE(rm.ok());
    REQUIRE(waitForCondition([&] { return !model.indexForFeed(feedA).isValid(); }));
    CHECK(removedSpy.count() >= 1);
    CHECK(model.totalUnread() == 2);
    CHECK(model.starredCount() == 0);
    CHECK(resetSpy.isEmpty());
}

TEST_CASE("SidebarModel renders feed icons, fallback glyph, and error/disabled badges",
          "[sidebar_model]") {
    test::StorageFixture fixture;
    Feed healthy = makeFeed(QStringLiteral("https://healthy.example.test/rss"),
                            QStringLiteral("Healthy Feed"));
    healthy.customTitle = QStringLiteral("Custom Name");
    healthy.iconBlob = makeTestPngBytes(Qt::darkGreen);
    const qint64 healthyId = fixture.addFeed(healthy);

    Feed warnFeed = makeFeed(QStringLiteral("https://warn.example.test/rss"),
                             QStringLiteral("Flaky Feed"));
    warnFeed.errorCount = 2;
    warnFeed.lastError = QStringLiteral("HTTP 503");
    const qint64 warnId = fixture.addFeed(warnFeed);

    Feed disabledFeed = makeFeed(QStringLiteral("https://dead.example.test/rss"),
                                 QStringLiteral("Gone Feed"));
    disabledFeed.errorCount = 3;
    disabledFeed.disabled = true;
    disabledFeed.lastError = QStringLiteral("HTTP 410");
    const qint64 disabledId = fixture.addFeed(disabledFeed);

    SidebarModel model(fixture.engine());
    REQUIRE(waitForCondition([&] { return model.isLoaded(); }));

    const QModelIndex healthyIdx = model.indexForFeed(healthyId);
    const QModelIndex warnIdx = model.indexForFeed(warnId);
    const QModelIndex disabledIdx = model.indexForFeed(disabledId);
    REQUIRE(healthyIdx.isValid());
    REQUIRE(warnIdx.isValid());
    REQUIRE(disabledIdx.isValid());

    // displayTitle() prefers customTitle, cached icon decoded from iconBlob.
    CHECK(model.data(healthyIdx, Qt::DisplayRole).toString() == QStringLiteral("Custom Name"));
    CHECK(model.data(healthyIdx, SidebarModel::HasCustomIconRole).toBool());
    CHECK_FALSE(qvariant_cast<QIcon>(model.data(healthyIdx, Qt::DecorationRole)).isNull());
    CHECK(static_cast<SidebarModel::ErrorState>(
              model.data(healthyIdx, SidebarModel::ErrorStateRole).toInt())
          == SidebarModel::ErrorState::None);

    // Fallback painted glyph when iconBlob is empty, plus amber warning badge at errorCount >= 2.
    CHECK_FALSE(model.data(warnIdx, SidebarModel::HasCustomIconRole).toBool());
    CHECK_FALSE(qvariant_cast<QIcon>(model.data(warnIdx, Qt::DecorationRole)).isNull());
    CHECK(static_cast<SidebarModel::ErrorState>(
              model.data(warnIdx, SidebarModel::ErrorStateRole).toInt())
          == SidebarModel::ErrorState::Warning);
    const ui::Theme light = ui::Theme::light();
    const QColor warnColor =
        SidebarDelegate::errorBadgeColor(SidebarModel::ErrorState::Warning, light);
    CHECK(warnColor.isValid());
    CHECK(warnColor != light.danger);

    // disabled == true renders red (theme.danger).
    CHECK(static_cast<SidebarModel::ErrorState>(
              model.data(disabledIdx, SidebarModel::ErrorStateRole).toInt())
          == SidebarModel::ErrorState::Disabled);
    CHECK(SidebarDelegate::errorBadgeColor(SidebarModel::ErrorState::Disabled, light)
          == light.danger);

    // Drag-drop scaffolding toggle works cleanly.
    CHECK(model.isDragDropEnabled());
    model.setDragDropEnabled(false);
    CHECK_FALSE(model.isDragDropEnabled());
    CHECK((model.flags(warnIdx) & Qt::ItemIsDragEnabled) == 0);
}

TEST_CASE("SidebarModel midnight tick with injected clock updates Today without full reload",
          "[sidebar_model]") {
    test::StorageFixture fixture;
    const qint64 feedId = fixture.addFeed(
        makeFeed(QStringLiteral("https://clock.example.test/rss"), QStringLiteral("Clock")));

    // Day 1: 2025-06-15 23:55:00 UTC.
    const QTimeZone utc = QTimeZone::utc();
    std::atomic<qint64> fakeNow{
        QDateTime(QDate(2025, 6, 15), QTime(23, 55, 0), utc).toSecsSinceEpoch()};

    // Insert 3 articles published on Day 1 at 20:00 UTC.
    const qint64 day1Post =
        QDateTime(QDate(2025, 6, 15), QTime(20, 0, 0), utc).toSecsSinceEpoch();
    insertArticles(fixture, feedId, QStringLiteral("day1"), 3, day1Post, /*emitDelta=*/false);

    SidebarModel model(fixture.engine());
    model.setClock([&] { return fakeNow.load(); }, utc);
    model.reload();
    REQUIRE(waitForCondition([&] { return model.isLoaded() && model.unreadToday() == 3; }));
    CHECK(model.totalUnread() == 3);

    QSignalSpy resetSpy(&model, &QAbstractItemModel::modelAboutToBeReset);

    // Advance injected clock past midnight to Day 2: 2025-06-16 00:01:00 UTC.
    fakeNow.store(QDateTime(QDate(2025, 6, 16), QTime(0, 1, 0), utc).toSecsSinceEpoch());
    model.checkMidnight();

    REQUIRE(waitForCondition([&] { return model.unreadToday() == 0; }));
    CHECK(model.totalUnread() == 3);
    CHECK(model.data(model.indexForSmartView(SidebarModel::SmartView::Today),
                     SidebarModel::UnreadCountRole)
              .toInt()
          == 0);
    CHECK(resetSpy.isEmpty());

    // Also verify the real QTimer fires across midnight automatically without calling checkMidnight.
    const qint64 day2Post =
        QDateTime(QDate(2025, 6, 16), QTime(18, 0, 0), utc).toSecsSinceEpoch();
    insertArticles(fixture, feedId, QStringLiteral("day2"), 2, day2Post, /*emitDelta=*/true);
    REQUIRE(waitForCondition([&] { return model.unreadToday() == 2; }));

    // Arm timer 1 second before Day 3 midnight, then advance fakeNow past midnight before it fires.
    fakeNow.store(QDateTime(QDate(2025, 6, 16), QTime(23, 59, 59), utc).toSecsSinceEpoch());
    model.setClock([&] { return fakeNow.load(); }, utc);
    fakeNow.store(QDateTime(QDate(2025, 6, 17), QTime(0, 0, 1), utc).toSecsSinceEpoch());
    REQUIRE(waitForCondition([&] { return model.unreadToday() == 0; }, 4000));
    CHECK(model.totalUnread() == 5);
    CHECK(resetSpy.isEmpty());
}

// ============================================================================
// T5.1 — Nested folders, drag/drop, cycle/depth rejection, delete cascade
// ============================================================================

TEST_CASE("Nested folders persist across restart, bubble counts, and filter recursively",
          "[sidebar_model][folders]") {
    test::StorageFixture fixture;
    SidebarModel model(fixture.engine());
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::Fatal);
    REQUIRE(waitForCondition([&] { return model.isLoaded(); }));

    // (a) Create A > B > C.
    const auto resA = awaitFuture(model.library().addFolder(QStringLiteral("A"), std::nullopt));
    REQUIRE(resA.ok());
    const auto resB = awaitFuture(model.library().addFolder(QStringLiteral("B"), resA.id));
    REQUIRE(resB.ok());
    const auto resC = awaitFuture(model.library().addFolder(QStringLiteral("C"), resB.id));
    REQUIRE(resC.ok());

    REQUIRE(waitForCondition([&] { return model.indexForFolder(resC.id).isValid(); }));
    CHECK(model.parent(model.indexForFolder(resB.id)) == model.indexForFolder(resA.id));
    CHECK(model.parent(model.indexForFolder(resC.id)) == model.indexForFolder(resB.id));

    // Add one feed to each of A, B, and C.
    const auto addFA = awaitFuture(model.library().addFeed(
        makeFeed(QStringLiteral("https://fa.example.test/rss"), QStringLiteral("Feed in A"),
                 resA.id)));
    REQUIRE(addFA.ok());

    const auto addFB = awaitFuture(model.library().addFeed(
        makeFeed(QStringLiteral("https://fb.example.test/rss"), QStringLiteral("Feed in B"),
                 resB.id)));
    REQUIRE(addFB.ok());

    const auto addFC = awaitFuture(model.library().addFeed(
        makeFeed(QStringLiteral("https://fc.example.test/rss"), QStringLiteral("Feed in C"),
                 resC.id)));
    REQUIRE(addFC.ok());

    REQUIRE(waitForCondition([&] { return model.indexForFeed(addFC.id).isValid(); }));

    // (f) Insert articles and verify subtree bubbling on A, B, C.
    insertArticles(fixture, addFA.id, QStringLiteral("fa"), 2);
    insertArticles(fixture, addFB.id, QStringLiteral("fb"), 3);
    insertArticles(fixture, addFC.id, QStringLiteral("fc"), 4);

    REQUIRE(waitForCondition([&] { return model.unreadForFolder(resA.id) == 9; }));
    CHECK(model.unreadForFolder(resB.id) == 7);
    CHECK(model.unreadForFolder(resC.id) == 4);

    // Moving Feed C out of C to root immediately re-bubbles unread counts on A, B, C.
    std::unique_ptr<QMimeData> dragFC(model.mimeData({model.indexForFeed(addFC.id)}));
    REQUIRE(dragFC != nullptr);
    REQUIRE(model.dropMimeData(dragFC.get(), Qt::MoveAction, -1, -1,
                               model.indexForSection(SidebarModel::Section::Folders)));
    REQUIRE(waitForCondition([&] { return model.unreadForFolder(resC.id) == 0; }));
    CHECK(model.unreadForFolder(resB.id) == 3);
    CHECK(model.unreadForFolder(resA.id) == 5);
    CHECK(model.totalUnread() == 9);

    // Move Feed C back into C.
    REQUIRE(model.dropMimeData(dragFC.get(), Qt::MoveAction, -1, -1,
                               model.indexForFolder(resC.id)));
    REQUIRE(waitForCondition([&] { return model.unreadForFolder(resA.id) == 9; }));

    // Restart simulation: a brand-new SidebarModel over the same DB produces the identical tree.
    SidebarModel restarted(fixture.engine());
    REQUIRE(waitForCondition([&] { return restarted.isLoaded(); }));
    CHECK(restarted.parent(restarted.indexForFolder(resB.id))
          == restarted.indexForFolder(resA.id));
    CHECK(restarted.parent(restarted.indexForFolder(resC.id))
          == restarted.indexForFolder(resB.id));
    CHECK(restarted.parent(restarted.indexForFeed(addFC.id)) == restarted.indexForFolder(resC.id));
    CHECK(restarted.unreadForFolder(resA.id) == 9);
    CHECK(restarted.unreadForFolder(resB.id) == 7);
    CHECK(restarted.unreadForFolder(resC.id) == 4);

    // (e) Selecting A emits recursive folder scope listing articles from A, B, and C.
    const auto scopeA = model.scopeForIndex(model.indexForFolder(resA.id));
    REQUIRE(scopeA.has_value());
    CHECK(scopeA->kind == Scope::Kind::Folder);
    CHECK(scopeA->id == resA.id);
    CHECK(scopeA->recursive);

    const QVector<ArticleListItem> listed = fixture.run([&](storage::StorageContext& ctx) {
        QVector<ArticleListItem> items;
        ArticleQuery q;
        q.scope = *scopeA;
        fixture.check(storage::ArticleRepository(ctx.db).page(q, {}, &items));
        return items;
    });
    CHECK(listed.size() == 9);
}

TEST_CASE("Drag/drop rejects folder cycles and depth > 32 with zero DB writes and reorders cleanly",
          "[sidebar_model][folders]") {
    test::StorageFixture fixture;
    SidebarModel model(fixture.engine());
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::Fatal);
    REQUIRE(waitForCondition([&] { return model.isLoaded(); }));

    const auto resA = awaitFuture(model.library().addFolder(QStringLiteral("A"), std::nullopt));
    const auto resB = awaitFuture(model.library().addFolder(QStringLiteral("B"), resA.id));
    const auto resC = awaitFuture(model.library().addFolder(QStringLiteral("C"), resB.id));
    const auto resD = awaitFuture(model.library().addFolder(QStringLiteral("D"), std::nullopt));
    const auto resE = awaitFuture(model.library().addFolder(QStringLiteral("E"), std::nullopt));
    REQUIRE(resA.ok());
    REQUIRE(resB.ok());
    REQUIRE(resC.ok());
    REQUIRE(resD.ok());
    REQUIRE(resE.ok());
    REQUIRE(waitForCondition([&] { return model.indexForFolder(resE.id).isValid(); }));

    // Snapshot DB before cycle attempt.
    const QVector<Folder> beforeCycle = listFoldersSql(fixture);

    // (b) Dragging A onto C (descendant) is rejected with zero DB writes.
    std::unique_ptr<QMimeData> dragA(model.mimeData({model.indexForFolder(resA.id)}));
    REQUIRE(dragA != nullptr);
    QSignalSpy rejectedSpy(&model, &SidebarModel::dropRejected);

    CHECK_FALSE(model.canDropMimeData(dragA.get(), Qt::MoveAction, -1, -1,
                                      model.indexForFolder(resC.id)));
    CHECK_FALSE(model.dropMimeData(dragA.get(), Qt::MoveAction, -1, -1,
                                   model.indexForFolder(resC.id)));
    REQUIRE(rejectedSpy.count() == 1);
    CHECK_FALSE(rejectedSpy.takeFirst().at(0).toString().isEmpty());

    // Dragging A onto itself is also rejected.
    CHECK_FALSE(model.dropMimeData(dragA.get(), Qt::MoveAction, -1, -1,
                                   model.indexForFolder(resA.id)));
    REQUIRE(rejectedSpy.count() == 1);

    const QVector<Folder> afterCycle = listFoldersSql(fixture);
    REQUIRE(afterCycle.size() == beforeCycle.size());
    for (int i = 0; i < static_cast<int>(beforeCycle.size()); ++i) {
        CHECK(afterCycle.at(i).id == beforeCycle.at(i).id);
        CHECK(afterCycle.at(i).parentId == beforeCycle.at(i).parentId);
        CHECK(afterCycle.at(i).position == beforeCycle.at(i).position);
    }

    // (c) Reorder root folders: currently [A(0), D(1), E(2)].
    // Drag A (row 0) between D and E (Qt passes row = 2) -> expected [D(0), A(1), E(2)].
    const QModelIndex foldersSec = model.indexForSection(SidebarModel::Section::Folders);
    REQUIRE(model.dropMimeData(dragA.get(), Qt::MoveAction, 2, 0, foldersSec));
    REQUIRE(waitForCondition([&] {
        return model.index(0, 0, foldersSec) == model.indexForFolder(resD.id)
               && model.index(1, 0, foldersSec) == model.indexForFolder(resA.id)
               && model.index(2, 0, foldersSec) == model.indexForFolder(resE.id);
    }));

    // Verify contiguous 0..2 positions persisted in SQLite.
    QVector<Folder> rootAfter;
    for (const Folder& f : listFoldersSql(fixture)) {
        if (!f.parentId.has_value()) rootAfter.append(f);
    }
    REQUIRE(rootAfter.size() == 3);
    CHECK(rootAfter.at(0).id == resD.id);
    CHECK(rootAfter.at(0).position == 0);
    CHECK(rootAfter.at(1).id == resA.id);
    CHECK(rootAfter.at(1).position == 1);
    CHECK(rootAfter.at(2).id == resE.id);
    CHECK(rootAfter.at(2).position == 2);

    // Depth > kMaxFolderDepth (32) rejection: build chain of depth 32 under E and reject moving D
    // into level 32, and reject moving a 2-level subtree into level 31 while allowing level 30.
    qint64 deepest = resE.id;
    qint64 level30 = 0;
    qint64 level31 = 0;
    for (int depth = 2; depth <= core::kMaxFolderDepth; ++depth) {
        const auto step = awaitFuture(
            model.library().addFolder(QStringLiteral("L%1").arg(depth), deepest));
        REQUIRE(step.ok());
        deepest = step.id;
        if (depth == core::kMaxFolderDepth - 2) level30 = deepest;
        if (depth == core::kMaxFolderDepth - 1) level31 = deepest;
    }
    REQUIRE(waitForCondition([&] { return model.indexForFolder(deepest).isValid(); }));
    CHECK(model.folderDepth(deepest) == core::kMaxFolderDepth);

    std::unique_ptr<QMimeData> dragD(model.mimeData({model.indexForFolder(resD.id)}));
    REQUIRE(dragD != nullptr);
    rejectedSpy.clear();
    CHECK_FALSE(model.dropMimeData(dragD.get(), Qt::MoveAction, -1, -1,
                                   model.indexForFolder(deepest)));
    CHECK(rejectedSpy.count() == 1);

    // 2-level subtree (D > DChild) cannot move into level 31 (31 + 2 = 33 > 32), but fits level 30.
    const auto resDChild = awaitFuture(model.library().addFolder(QStringLiteral("DChild"), resD.id));
    REQUIRE(resDChild.ok());
    REQUIRE(waitForCondition([&] { return model.indexForFolder(resDChild.id).isValid(); }));
    CHECK(model.folderSubtreeHeight(resD.id) == 2);
    rejectedSpy.clear();
    CHECK_FALSE(model.dropMimeData(dragD.get(), Qt::MoveAction, -1, -1,
                                   model.indexForFolder(level31)));
    CHECK(rejectedSpy.count() == 1);
    REQUIRE(model.dropMimeData(dragD.get(), Qt::MoveAction, -1, -1,
                               model.indexForFolder(level30)));
    REQUIRE(waitForCondition([&] {
        return model.parent(model.indexForFolder(resD.id)) == model.indexForFolder(level30);
    }));
    CHECK(model.folderDepth(resDChild.id) == core::kMaxFolderDepth);

    // Duplicate sibling name rejection on drag/drop writes zero DB changes.
    const auto dupSrc = awaitFuture(model.library().addFolder(QStringLiteral("Dup"), std::nullopt));
    const auto dupDst = awaitFuture(model.library().addFolder(QStringLiteral("dup"), resA.id));
    REQUIRE(dupSrc.ok());
    REQUIRE(dupDst.ok());
    REQUIRE(waitForCondition([&] { return model.indexForFolder(dupDst.id).isValid(); }));
    std::unique_ptr<QMimeData> dragDup(model.mimeData({model.indexForFolder(dupSrc.id)}));
    REQUIRE(dragDup != nullptr);
    rejectedSpy.clear();
    CHECK_FALSE(model.dropMimeData(dragDup.get(), Qt::MoveAction, -1, -1,
                                   model.indexForFolder(resA.id)));
    CHECK(rejectedSpy.count() == 1);
}

TEST_CASE("Mixed folder and feed drag/drop resequences source and target contiguously 0..n-1",
          "[sidebar_model][folders]") {
    test::StorageFixture fixture;
    SidebarModel model(fixture.engine());
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::Fatal);
    REQUIRE(waitForCondition([&] { return model.isLoaded(); }));

    const auto box = awaitFuture(model.library().addFolder(QStringLiteral("Box"), std::nullopt));
    const auto other =
        awaitFuture(model.library().addFolder(QStringLiteral("Other"), std::nullopt));
    REQUIRE(box.ok());
    REQUIRE(other.ok());

    const auto s0 = awaitFuture(model.library().addFolder(QStringLiteral("Sub0"), box.id));
    const auto s1 = awaitFuture(model.library().addFolder(QStringLiteral("Sub1"), box.id));
    const auto s2 = awaitFuture(model.library().addFolder(QStringLiteral("Sub2"), box.id));
    REQUIRE(s0.ok());
    REQUIRE(s1.ok());
    REQUIRE(s2.ok());

    const auto f0 = awaitFuture(model.library().addFeed(
        makeFeed(QStringLiteral("https://f0.example.test/rss"), QStringLiteral("F0"), box.id)));
    const auto f1 = awaitFuture(model.library().addFeed(
        makeFeed(QStringLiteral("https://f1.example.test/rss"), QStringLiteral("F1"), box.id)));
    const auto f2 = awaitFuture(model.library().addFeed(
        makeFeed(QStringLiteral("https://f2.example.test/rss"), QStringLiteral("F2"), box.id)));
    REQUIRE(f0.ok());
    REQUIRE(f1.ok());
    REQUIRE(f2.ok());

    REQUIRE(waitForCondition([&] { return model.indexForFeed(f2.id).isValid(); }));
    const QModelIndex boxIdx = model.indexForFolder(box.id);
    REQUIRE(model.rowCount(boxIdx) == 6);  // [Sub0(0), Sub1(1), Sub2(2), F0(3), F1(4), F2(5)]

    // Downward feed move inside mixed folder: drag F0 (row 3) between F1 and F2 (row 5)
    // -> expected [F1(0), F0(1), F2(2)].
    std::unique_ptr<QMimeData> dragF0(model.mimeData({model.indexForFeed(f0.id)}));
    REQUIRE(dragF0 != nullptr);
    REQUIRE(model.dropMimeData(dragF0.get(), Qt::MoveAction, 5, 0, boxIdx));
    REQUIRE(waitForCondition([&] {
        return model.index(3, 0, boxIdx) == model.indexForFeed(f1.id)
               && model.index(4, 0, boxIdx) == model.indexForFeed(f0.id)
               && model.index(5, 0, boxIdx) == model.indexForFeed(f2.id);
    }));

    // Upward feed move inside mixed folder: drag F2 (row 5) to row 3 (start of feeds)
    // -> expected [F2(0), F1(1), F0(2)].
    std::unique_ptr<QMimeData> dragF2(model.mimeData({model.indexForFeed(f2.id)}));
    REQUIRE(dragF2 != nullptr);
    REQUIRE(model.dropMimeData(dragF2.get(), Qt::MoveAction, 3, 0, boxIdx));
    REQUIRE(waitForCondition([&] {
        return model.index(3, 0, boxIdx) == model.indexForFeed(f2.id)
               && model.index(4, 0, boxIdx) == model.indexForFeed(f1.id)
               && model.index(5, 0, boxIdx) == model.indexForFeed(f0.id);
    }));

    // Cross-parent feed move: move F2 (position 0 in Box) into Other -> Box's remaining feeds
    // [F1, F0] must be resequenced contiguously 0..1 (no gap at 0!).
    REQUIRE(model.dropMimeData(dragF2.get(), Qt::MoveAction, -1, -1,
                               model.indexForFolder(other.id)));
    REQUIRE(waitForCondition(
        [&] { return model.parent(model.indexForFeed(f2.id)) == model.indexForFolder(other.id); }));

    QVector<Feed> boxFeedsSql;
    for (const Feed& f : listFeedsSql(fixture)) {
        if (f.folderId == box.id) boxFeedsSql.append(f);
    }
    REQUIRE(boxFeedsSql.size() == 2);
    CHECK(boxFeedsSql.at(0).id == f1.id);
    CHECK(boxFeedsSql.at(0).position == 0);
    CHECK(boxFeedsSql.at(1).id == f0.id);
    CHECK(boxFeedsSql.at(1).position == 1);

    // Cross-parent folder move: move Sub0 (position 0 in Box) into Other -> Box's remaining
    // subfolders [Sub1, Sub2] must be resequenced contiguously 0..1 (no gap at 0!).
    std::unique_ptr<QMimeData> dragS0(model.mimeData({model.indexForFolder(s0.id)}));
    REQUIRE(dragS0 != nullptr);
    REQUIRE(model.dropMimeData(dragS0.get(), Qt::MoveAction, -1, -1,
                               model.indexForFolder(other.id)));
    REQUIRE(waitForCondition([&] {
        return model.parent(model.indexForFolder(s0.id)) == model.indexForFolder(other.id);
    }));

    QVector<Folder> boxFoldersSql;
    for (const Folder& f : listFoldersSql(fixture)) {
        if (f.parentId == box.id) boxFoldersSql.append(f);
    }
    REQUIRE(boxFoldersSql.size() == 2);
    CHECK(boxFoldersSql.at(0).id == s1.id);
    CHECK(boxFoldersSql.at(0).position == 0);
    CHECK(boxFoldersSql.at(1).id == s2.id);
    CHECK(boxFoldersSql.at(1).position == 1);
}

TEST_CASE("Simultaneous folder delete, reparent, reversal, and feed move pass model tester",
          "[sidebar_model][folders]") {
    test::StorageFixture fixture;
    SidebarModel model(fixture.engine());
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::Fatal);
    REQUIRE(waitForCondition([&] { return model.isLoaded(); }));

    // Initial tree: A > B > C, X > Y (feed F1 in Y, feed F2 in C).
    const auto a = awaitFuture(model.library().addFolder(QStringLiteral("A"), std::nullopt));
    const auto b = awaitFuture(model.library().addFolder(QStringLiteral("B"), a.id));
    const auto c = awaitFuture(model.library().addFolder(QStringLiteral("C"), b.id));
    const auto x = awaitFuture(model.library().addFolder(QStringLiteral("X"), std::nullopt));
    const auto y = awaitFuture(model.library().addFolder(QStringLiteral("Y"), x.id));
    REQUIRE(a.ok());
    REQUIRE(b.ok());
    REQUIRE(c.ok());
    REQUIRE(x.ok());
    REQUIRE(y.ok());

    const auto f1 = awaitFuture(model.library().addFeed(
        makeFeed(QStringLiteral("https://m1.example.test/rss"), QStringLiteral("M1"), y.id)));
    const auto f2 = awaitFuture(model.library().addFeed(
        makeFeed(QStringLiteral("https://m2.example.test/rss"), QStringLiteral("M2"), c.id)));
    REQUIRE(f1.ok());
    REQUIRE(f2.ok());
    REQUIRE(waitForCondition([&] { return model.indexForFeed(f2.id).isValid(); }));

    // Apply a compound mutation in ONE DB transaction:
    //   1. Reverse A > B > C into C (root) > B > A
    //   2. Delete X (cascades Y, evacuates F1 to root)
    //   3. Move F2 from C to A
    fixture.run([&](storage::StorageContext& ctx) {
        storage::Transaction tx(ctx.db, "compound tree mutation");
        fixture.check(tx.failure());
        storage::FolderRepository fr(ctx.db);
        fixture.check(fr.move(c.id, std::nullopt, 0));
        fixture.check(fr.move(b.id, c.id, 0));
        fixture.check(fr.move(a.id, b.id, 0));
        fixture.check(fr.remove(x.id));
        storage::PlaceResult placed{};
        fixture.check(storage::LibraryRepository(ctx.db).placeFeed(f2.id, a.id, 0, &placed));
        fixture.check(tx.commit());
        ctx.deltas.feedsChanged();
        return 0;
    });

    REQUIRE(waitForCondition([&] {
        return !model.indexForFolder(x.id).isValid() && !model.indexForFolder(y.id).isValid()
               && model.parent(model.indexForFolder(c.id))
                      == model.indexForSection(SidebarModel::Section::Folders)
               && model.parent(model.indexForFolder(b.id)) == model.indexForFolder(c.id)
               && model.parent(model.indexForFolder(a.id)) == model.indexForFolder(b.id)
               && model.parent(model.indexForFeed(f1.id))
                      == model.indexForSection(SidebarModel::Section::Folders)
               && model.parent(model.indexForFeed(f2.id)) == model.indexForFolder(a.id);
    }));
}

TEST_CASE("Folder delete reports subfolder, feed, and rule cascade and moves feeds to root",
          "[sidebar_model][folders]") {
    test::StorageFixture fixture;
    SidebarModel model(fixture.engine());
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::Fatal);
    REQUIRE(waitForCondition([&] { return model.isLoaded(); }));

    const auto resA = awaitFuture(model.library().addFolder(QStringLiteral("A"), std::nullopt));
    const auto resB = awaitFuture(model.library().addFolder(QStringLiteral("B"), resA.id));
    const auto resC = awaitFuture(model.library().addFolder(QStringLiteral("C"), resB.id));
    REQUIRE(resA.ok());
    REQUIRE(resB.ok());
    REQUIRE(resC.ok());

    const auto addFB = awaitFuture(model.library().addFeed(
        makeFeed(QStringLiteral("https://in-b.example.test/rss"), QStringLiteral("In B"),
                 resB.id)));
    REQUIRE(addFB.ok());

    const auto addFC = awaitFuture(model.library().addFeed(
        makeFeed(QStringLiteral("https://in-c.example.test/rss"), QStringLiteral("In C"),
                 resC.id)));
    REQUIRE(addFC.ok());

    // Attach 1 rule scoped to subfolder C (cascades when B is deleted).
    const qint64 ruleId = fixture.run([&](storage::StorageContext& ctx) {
        storage::StoredRule rule;
        rule.name = QStringLiteral("Star release posts");
        rule.createdAt = kBaseNow;
        rule.definition.enabled = true;
        rule.definition.scope = core::RuleScope::Folder;
        rule.definition.scopeId = resC.id;
        rule.definition.matchJson = QStringLiteral(
            R"({"version":1,"all":[{"field":"title","op":"contains","value":"release"}]})");
        rule.definition.actionJson =
            QStringLiteral(R"({"version":1,"actions":[{"type":"star"}]})");
        qint64 id = 0;
        fixture.check(storage::RuleRepository(ctx.db).insert(rule, &id));
        return id;
    });
    REQUIRE(ruleId > 0);
    REQUIRE(waitForCondition([&] { return model.indexForFeed(addFC.id).isValid(); }));

    // (d) Single-query impact check and delete dialog wording.
    const storage::FolderImpact impact = awaitFuture(model.library().folderImpact(resB.id));
    CHECK(impact.subfolders == 1);
    CHECK(impact.feeds == 2);
    CHECK(impact.rules == 1);

    const QString dialogText = ui::formatDeleteFolderMessage(QStringLiteral("B"), impact);
    CHECK(dialogText.contains(QStringLiteral("1 subfolder")));
    CHECK(dialogText.contains(QStringLiteral("2 feeds")));
    CHECK(dialogText.contains(QStringLiteral("1 rule")));

    // Delete B -> C removed, rule cascade-deleted, feeds moved to root (folder_id IS NULL).
    const auto removed = awaitFuture(model.library().removeFolder(resB.id));
    REQUIRE(removed.ok());

    REQUIRE(waitForCondition([&] {
        return !model.indexForFolder(resB.id).isValid()
               && !model.indexForFolder(resC.id).isValid()
               && model.parent(model.indexForFeed(addFB.id))
                      == model.indexForSection(SidebarModel::Section::Folders)
               && model.parent(model.indexForFeed(addFC.id))
                      == model.indexForSection(SidebarModel::Section::Folders);
    }));

    for (const Feed& f : listFeedsSql(fixture)) {
        if (f.id == addFB.id || f.id == addFC.id) {
            CHECK_FALSE(f.folderId.has_value());
        }
    }
    const int remainingRules = fixture.run([&](storage::StorageContext& ctx) {
        QVector<storage::StoredRule> rules;
        fixture.check(storage::RuleRepository(ctx.db).list(&rules));
        return static_cast<int>(rules.size());
    });
    CHECK(remainingRules == 0);
}

// ============================================================================
// T5.2 — Tags section, uniqueness, counts, drag-drop article onto tag, cascade
// ============================================================================

TEST_CASE("Tags enforce case-insensitive uniqueness, track unread counts, accept article drops, "
          "and cascade cleanly",
          "[sidebar_model][tags]") {
    test::StorageFixture fixture;
    services::ArticleActions actions(fixture.engine(), fixture.settings());
    SidebarModel model(fixture.engine(), nullptr, &actions);
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::Fatal);
    REQUIRE(waitForCondition([&] { return model.isLoaded(); }));

    // (a) "Release" and "release" -> single tag; color validated at boundary.
    const auto badColor =
        awaitFuture(model.library().addTag(QStringLiteral("Bad"), QStringLiteral("not-a-color")));
    CHECK_FALSE(badColor.ok());

    const auto t1 =
        awaitFuture(model.library().addTag(QStringLiteral("Release"), QStringLiteral("#2a7a3b")));
    REQUIRE(t1.ok());
    CHECK_FALSE(t1.existed);

    const auto t2 =
        awaitFuture(model.library().addTag(QStringLiteral("  release "), QStringLiteral("#ff0000")));
    REQUIRE(t2.ok());
    CHECK(t2.existed);
    CHECK(t2.id == t1.id);

    REQUIRE(waitForCondition([&] { return model.indexForTag(t1.id).isValid(); }));
    const QModelIndex tagsSec = model.indexForSection(SidebarModel::Section::Tags);
    REQUIRE(model.rowCount(tagsSec) == 1);
    const QModelIndex tagIdx = model.indexForTag(t1.id);
    CHECK(qvariant_cast<QColor>(model.data(tagIdx, SidebarModel::TagColorRole))
          == QColor(QStringLiteral("#2a7a3b")));

    // (b) & (d) Insert 3 unread articles, drag-drop them onto the tag row in SidebarModel.
    const auto addedFeed = awaitFuture(model.library().addFeed(
        makeFeed(QStringLiteral("https://tag.example.test/rss"), QStringLiteral("Tag Feed"))));
    REQUIRE(addedFeed.ok());
    const qint64 feedId = addedFeed.id;
    REQUIRE(waitForCondition([&] { return model.indexForFeed(feedId).isValid(); }));

    const QVector<qint64> articleIds = insertArticles(fixture, feedId, QStringLiteral("rel"), 3);
    REQUIRE(waitForCondition([&] { return model.unreadForFeed(feedId) == 3; }));
    CHECK(model.totalUnread() == 3);

    QMimeData articleMime;
    QByteArrayList encoded;
    for (const qint64 id : articleIds) encoded.append(QByteArray::number(id));
    articleMime.setData(SidebarModel::articleIdsMimeType(), encoded.join(','));
    CHECK(SidebarModel::articleIdsMimeType() == QStringLiteral("application/x-tide-article-ids"));

    QSignalSpy taggedSpy(&model, &SidebarModel::articlesTagged);
    REQUIRE(model.canDropMimeData(&articleMime, Qt::CopyAction, -1, -1, tagIdx));
    REQUIRE(model.dropMimeData(&articleMime, Qt::CopyAction, -1, -1, tagIdx));
    CHECK(taggedSpy.count() == 1);

    REQUIRE(waitForCondition([&] { return model.unreadForTag(t1.id) == 3; }));
    CHECK(model.data(tagIdx, SidebarModel::UnreadCountRole).toInt() == 3);

    // Selecting the tag filters to exactly those 3 articles with hasTags == true.
    const auto tagScope = model.scopeForIndex(tagIdx);
    REQUIRE(tagScope.has_value());
    CHECK(tagScope->kind == Scope::Kind::Tag);
    CHECK(tagScope->id == t1.id);

    const QVector<ArticleListItem> taggedArticles = fixture.run([&](storage::StorageContext& ctx) {
        QVector<ArticleListItem> items;
        ArticleQuery q;
        q.scope = *tagScope;
        fixture.check(storage::ArticleRepository(ctx.db).page(q, {}, &items));
        return items;
    });
    REQUIRE(taggedArticles.size() == 3);
    for (const ArticleListItem& item : taggedArticles) CHECK(item.hasTags);

    // Marking 1 read decrements tag unread count to 2.
    markArticlesRead(fixture, {articleIds.at(0)}, true);
    REQUIRE(waitForCondition([&] { return model.unreadForTag(t1.id) == 2; }));

    // (e) Feed tags persist and cascade cleanly on BOTH feed delete and tag delete.
    const auto secondFeed = awaitFuture(model.library().addFeed(
        makeFeed(QStringLiteral("https://tag2.example.test/rss"), QStringLiteral("Tag Feed 2"))));
    REQUIRE(secondFeed.ok());
    REQUIRE(awaitFuture(model.library().setFeedTags(secondFeed.id, {t1.id})).ok());
    CHECK(awaitFuture(model.library().feedTags(secondFeed.id)).size() == 1);
    REQUIRE(awaitFuture(model.library().removeFeed(secondFeed.id)).ok());
    CHECK(awaitFuture(model.library().feedTags(secondFeed.id)).isEmpty());

    REQUIRE(awaitFuture(model.library().setFeedTags(feedId, {t1.id})).ok());
    const QVector<Tag> feedTags = awaitFuture(model.library().feedTags(feedId));
    REQUIRE(feedTags.size() == 1);
    CHECK(feedTags.at(0).id == t1.id);

    // (c) Deleting the tag removes join rows (article_tag + feed_tag) and leaves articles intact.
    REQUIRE(awaitFuture(model.library().removeTag(t1.id)).ok());
    REQUIRE(waitForCondition([&] { return !model.indexForTag(t1.id).isValid(); }));
    CHECK(awaitFuture(model.library().feedTags(feedId)).isEmpty());

    const int remainingArticles = fixture.run([&](storage::StorageContext& ctx) {
        int count = 0;
        fixture.check(storage::ArticleRepository(ctx.db).count(Scope::feed(feedId), {}, &count));
        return count;
    });
    CHECK(remainingArticles == 3);

    // Also verify article drop-to-tag fallback path when SidebarModel has no ArticleActions.
    const auto t3 =
        awaitFuture(model.library().addTag(QStringLiteral("Fallback"), QStringLiteral("#8b5cf6")));
    REQUIRE(t3.ok());
    SidebarModel standalone(fixture.engine());
    REQUIRE(waitForCondition(
        [&] { return standalone.isLoaded() && standalone.indexForTag(t3.id).isValid(); }));
    const QModelIndex standaloneTagIdx = standalone.indexForTag(t3.id);
    QMimeData singleArticleMime;
    singleArticleMime.setData(SidebarModel::articleIdsMimeType(),
                              QByteArray::number(articleIds.at(1)));
    // Dropping onto a non-Tag row (e.g. a Feed) is rejected.
    CHECK_FALSE(standalone.canDropMimeData(&singleArticleMime, Qt::CopyAction, -1, -1,
                                           standalone.indexForFeed(feedId)));
    REQUIRE(standalone.dropMimeData(&singleArticleMime, Qt::CopyAction, -1, -1, standaloneTagIdx));
    REQUIRE(waitForCondition([&] { return standalone.unreadForTag(t3.id) == 1; }));
}

// ============================================================================
// T5.3 — Saved searches in sidebar + SidebarView context menus & rendering
// ============================================================================

TEST_CASE("Saved searches load in position order, edit, reorder, delete, and survive restart",
          "[sidebar_model][saved_searches]") {
    test::StorageFixture fixture;

    auto addSaved = [&](const QString& name, const QString& query, int pos) {
        return fixture.run([&](storage::StorageContext& ctx) {
            storage::SavedSearch s;
            s.name = name;
            s.query = query;
            s.position = pos;
            s.createdAt = kBaseNow;
            qint64 id = 0;
            fixture.check(storage::SavedSearchRepository(ctx.db).insert(s, &id));
            ctx.deltas.feedsChanged();
            return id;
        });
    };

    const qint64 s1 = addSaved(QStringLiteral("Rust"), QStringLiteral("rust is:unread"), 0);
    const qint64 s2 = addSaved(QStringLiteral("C++"), QStringLiteral("\"C++\" after:7d"), 1);

    SidebarModel model(fixture.engine());
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::Fatal);
    REQUIRE(waitForCondition([&] { return model.isLoaded(); }));

    const QModelIndex sec = model.indexForSection(SidebarModel::Section::SavedSearches);
    REQUIRE(model.rowCount(sec) == 2);
    CHECK(model.index(0, 0, sec) == model.indexForSavedSearch(s1));
    CHECK(model.index(1, 0, sec) == model.indexForSavedSearch(s2));

    // Selecting emits both savedSearchSelected and scopeSelected(Scope::Search).
    QVector<storage::SavedSearch> selectedSearches;
    QVector<Scope> selectedScopes;
    QObject::connect(&model, &SidebarModel::savedSearchSelected,
                     [&](const storage::SavedSearch& s) { selectedSearches.append(s); });
    QObject::connect(&model, &SidebarModel::scopeSelected,
                     [&](const Scope& s) { selectedScopes.append(s); });

    model.selectIndex(model.indexForSavedSearch(s1));
    REQUIRE(selectedSearches.size() == 1);
    CHECK(selectedSearches.at(0).id == s1);
    REQUIRE(selectedScopes.size() == 1);
    CHECK(selectedScopes.at(0).kind == Scope::Kind::Search);
    CHECK(selectedScopes.at(0).searchQuery == QStringLiteral("rust is:unread"));

    // Rename & edit saved search.
    storage::SavedSearch edited = *model.savedSearchById(s1);
    edited.name = QStringLiteral("Rust Releases");
    edited.notify = true;
    REQUIRE(awaitFuture(model.updateSavedSearch(edited)).ok());
    REQUIRE(waitForCondition([&] {
        return model.data(model.indexForSavedSearch(s1), Qt::DisplayRole).toString()
               == QStringLiteral("Rust Releases");
    }));
    CHECK(model.data(model.indexForSavedSearch(s1), SidebarModel::SavedSearchNotifyRole).toBool());

    // Reorder via drag-drop: drag s2 (row 1) to row 0 -> [s2, s1].
    std::unique_ptr<QMimeData> dragS2(model.mimeData({model.indexForSavedSearch(s2)}));
    REQUIRE(dragS2 != nullptr);
    REQUIRE(model.dropMimeData(dragS2.get(), Qt::MoveAction, 0, 0, sec));
    REQUIRE(waitForCondition(
        [&] { return model.index(0, 0, sec) == model.indexForSavedSearch(s2); }));

    // Fresh model sees persisted order and edits.
    SidebarModel reloaded(fixture.engine());
    REQUIRE(waitForCondition([&] { return reloaded.isLoaded(); }));
    CHECK(reloaded.index(0, 0, reloaded.indexForSection(SidebarModel::Section::SavedSearches))
          == reloaded.indexForSavedSearch(s2));
    CHECK(reloaded.data(reloaded.indexForSavedSearch(s1), Qt::DisplayRole).toString()
          == QStringLiteral("Rust Releases"));

    // Delete saved search.
    REQUIRE(awaitFuture(model.library().removeSavedSearch(s2)).ok());
    REQUIRE(waitForCondition([&] { return !model.indexForSavedSearch(s2).isValid(); }));
    CHECK(model.rowCount(sec) == 1);
}

TEST_CASE("SidebarView renders offscreen, builds context menus, and wires selection",
          "[sidebar_model][folders][tags]") {
    test::StorageFixture fixture;
    ui::ThemeManager themes(fixture.settings());
    SidebarModel model(fixture.engine());
    REQUIRE(waitForCondition([&] { return model.isLoaded(); }));

    const auto fRes = awaitFuture(model.library().addFolder(QStringLiteral("Tech"), std::nullopt));
    REQUIRE(fRes.ok());
    Feed feed =
        makeFeed(QStringLiteral("https://lwn.example.test/rss"), QStringLiteral("LWN"), fRes.id);
    feed.errorCount = 2;
    const auto feedRes = awaitFuture(model.library().addFeed(feed));
    REQUIRE(feedRes.ok());
    const auto tagRes =
        awaitFuture(model.library().addTag(QStringLiteral("kernel"), QStringLiteral("#3b82f6")));
    REQUIRE(tagRes.ok());
    const qint64 ssId = fixture.run([&](storage::StorageContext& ctx) {
        storage::SavedSearch s;
        s.name = QStringLiteral("Linux");
        s.query = QStringLiteral("linux");
        s.createdAt = kBaseNow;
        qint64 id = 0;
        fixture.check(storage::SavedSearchRepository(ctx.db).insert(s, &id));
        ctx.deltas.feedsChanged();
        return id;
    });
    insertArticles(fixture, feedRes.id, QStringLiteral("lwn"), 4);

    REQUIRE(waitForCondition([&] {
        return model.indexForFeed(feedRes.id).isValid() && model.indexForTag(tagRes.id).isValid()
               && model.indexForSavedSearch(ssId).isValid() && model.unreadForFeed(feedRes.id) == 4;
    }));

    ui::AppContext ctx;
    ctx.engine = &fixture.engine();
    ctx.settings = &fixture.settings();
    ctx.theme = &themes;

    SidebarView view(model, ctx);
    view.resize(240, 500);
    view.show();
    view.expandAll();
    QCoreApplication::processEvents();

    // Offscreen paint check via grab() exercises SidebarDelegate::paint across all 4 sections.
    const QPixmap rendered = view.grab();
    CHECK_FALSE(rendered.isNull());
    CHECK(rendered.width() == 240);

    // Feed context menu contains all T5.1 #3 actions.
    auto feedMenu = view.buildContextMenu(model.indexForFeed(feedRes.id));
    REQUIRE(feedMenu != nullptr);
    const QStringList feedActions = menuActionTexts(*feedMenu);
    CHECK(feedActions.contains(QStringLiteral("Refresh Now")));
    CHECK(feedActions.contains(QStringLiteral("Mark Feed Read")));
    CHECK(feedActions.contains(QStringLiteral("Rename…")));
    CHECK(feedActions.contains(QStringLiteral("Move to Folder…")));
    CHECK(feedActions.contains(QStringLiteral("Edit Settings…")));
    CHECK(feedActions.contains(QStringLiteral("View Fetch Diagnostics…")));
    CHECK(feedActions.contains(QStringLiteral("Copy Feed URL")));
    CHECK(feedActions.contains(QStringLiteral("Unsubscribe…")));

    // Folder context menu contains all T5.1 #3 actions.
    auto folderMenu = view.buildContextMenu(model.indexForFolder(fRes.id));
    REQUIRE(folderMenu != nullptr);
    const QStringList folderActions = menuActionTexts(*folderMenu);
    CHECK(folderActions.contains(QStringLiteral("Mark Folder Read")));
    CHECK(folderActions.contains(QStringLiteral("New Subfolder…")));
    CHECK(folderActions.contains(QStringLiteral("Rename…")));
    CHECK(folderActions.contains(QStringLiteral("Delete Folder…")));

    // Tag & SavedSearch context menus.
    auto tagMenu = view.buildContextMenu(model.indexForTag(tagRes.id));
    REQUIRE(tagMenu != nullptr);
    CHECK(menuActionTexts(*tagMenu).contains(QStringLiteral("Edit Tag…")));
    CHECK(menuActionTexts(*tagMenu).contains(QStringLiteral("Delete Tag…")));

    auto ssMenu = view.buildContextMenu(model.indexForSavedSearch(ssId));
    REQUIRE(ssMenu != nullptr);
    CHECK(menuActionTexts(*ssMenu).contains(QStringLiteral("Rename / Edit…")));
    CHECK(menuActionTexts(*ssMenu).contains(QStringLiteral("Delete Saved Search…")));

    // Programmatic selection reveals nested feed and emits scopeSelected (including re-select).
    QVector<Scope> scopes;
    QObject::connect(&view, &SidebarView::scopeSelected,
                     [&](const Scope& s) { scopes.append(s); });
    view.selectFeed(feedRes.id);
    REQUIRE(scopes.size() == 1);
    CHECK(scopes.at(0).kind == Scope::Kind::Feed);
    CHECK(scopes.at(0).id == feedRes.id);

    view.selectFeed(feedRes.id);
    CHECK(scopes.size() == 2);

    // Live dragDropEnabled synchronization from SidebarModel -> SidebarView.
    CHECK(view.dragEnabled());
    CHECK(view.acceptDrops());
    model.setDragDropEnabled(false);
    CHECK_FALSE(view.dragEnabled());
    CHECK_FALSE(view.acceptDrops());
    model.setDragDropEnabled(true);
    CHECK(view.dragEnabled());
    CHECK(view.acceptDrops());
}
