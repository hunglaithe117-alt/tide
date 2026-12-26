// UI tests for standalone dialogs (AddFeedDialog, ImportReportDialog, OpmlIoController,
// IconDecoderQt, FeedSettingsDialog, FeedDiagnosticsDialog, LicensesDialog) and stacked views
// (BriefingView, DashboardView).
#include <catch2/catch_test_macros.hpp>

#include <QBuffer>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QImage>
#include <QKeyEvent>
#include <QSettings>
#include <QSignalSpy>
#include <QTest>

#include <functional>

#include "services/article_actions.h"
#include "services/briefing_service.h"
#include "services/dashboard_service.h"
#include "services/icon_decoder.h"
#include "services/opml_service.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/dashboard_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/fetch_log_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/library_repository.h"
#include "storage/repositories/tag_repository.h"
#include "support/sanitizer.h"
#include "support/storage_fixture.h"
#include "ui/app_context.h"
#include "ui/dialogs/add_feed_dialog.h"
#include "ui/dialogs/feed_diagnostics_dialog.h"
#include "ui/dialogs/feed_settings_dialog.h"
#include "ui/dialogs/icon_decoder_qt.h"
#include "ui/dialogs/import_report_dialog.h"
#include "ui/dialogs/licenses_dialog.h"
#include "ui/dialogs/opml_io_dialog.h"
#include "ui/views/briefing_view.h"
#include "ui/views/dashboard_view.h"

using namespace tide;
using test::StorageFixture;

namespace {

bool waitUntil(const std::function<bool()>& condition, int timeoutMs = 4000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs * tide::test::kTimeScale) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return true;
}

qint64 addFolder(StorageFixture& fixture, const QString& name,
                 std::optional<qint64> parentId = std::nullopt, int position = 0) {
    return fixture.run([&](storage::StorageContext& context) {
        Folder folder;
        folder.name = name;
        folder.parentId = parentId;
        folder.position = position;
        qint64 id = 0;
        StorageFixture::check(storage::FolderRepository(context.db).insert(folder, &id));
        return id;
    });
}

qint64 addArticle(StorageFixture& fixture, qint64 feedId, const QString& title,
                  qint64 publishedAt) {
    return fixture.run([&](storage::StorageContext& context) {
        storage::IngestArticle article;
        article.guid = title + QString::number(publishedAt);
        article.title = title;
        article.hash = article.guid;
        article.contentText = title;
        article.publishedAt = publishedAt;
        storage::UpsertOutcome outcome;
        StorageFixture::check(storage::ArticleRepository(context.db)
                                  .upsert(feedId, article, publishedAt, 0, &outcome));
        return outcome.id;
    });
}

ui::AppContext makeContext(StorageFixture& fixture, services::ArticleActions* actions = nullptr) {
    ui::AppContext context;
    context.engine = &fixture.engine();
    context.settings = &fixture.settings();
    context.articleActions = actions;
    return context;
}

qint64 fixedNoon() {
    return QDateTime(QDate(2026, 3, 10), QTime(12, 0)).toSecsSinceEpoch();
}

}  // namespace

// ---- T4.5b: IconDecoderQt

TEST_CASE("IconDecoderQt downscales 256x256 PNG to <=64x64 and rejects corrupt input",
          "[dialogs_and_views][icon_decoder]") {
    ui::IconDecoderQt decoder;

    QImage large(256, 128, QImage::Format_ARGB32);
    large.fill(QColor(0x10, 0x80, 0x90));
    QByteArray largePng;
    {
        QBuffer buf(&largePng);
        REQUIRE(buf.open(QIODevice::WriteOnly));
        REQUIRE(large.save(&buf, "PNG"));
    }

    const QByteArray scaledBytes = decoder.toIconPng(largePng);
    REQUIRE_FALSE(scaledBytes.isEmpty());
    QImage scaled;
    REQUIRE(scaled.loadFromData(scaledBytes, "PNG"));
    CHECK(scaled.width() == services::kFeedIconPixels);
    CHECK(scaled.height() == 32);

    // Small icon stays untouched in dimensions.
    QImage small(32, 32, QImage::Format_ARGB32);
    small.fill(Qt::red);
    QByteArray smallPng;
    {
        QBuffer buf(&smallPng);
        REQUIRE(buf.open(QIODevice::WriteOnly));
        REQUIRE(small.save(&buf, "PNG"));
    }
    const QByteArray smallOut = decoder.toIconPng(smallPng);
    REQUIRE_FALSE(smallOut.isEmpty());
    QImage smallDecoded;
    REQUIRE(smallDecoded.loadFromData(smallOut, "PNG"));
    CHECK(smallDecoded.width() == 32);
    CHECK(smallDecoded.height() == 32);

    // Rejects empty and corrupted bytes.
    CHECK(decoder.toIconPng(QByteArray()).isEmpty());
    CHECK(decoder.toIconPng(QByteArray("not a valid image payload at all")).isEmpty());
}

// ---- T4.5b: AddFeedDialog

TEST_CASE("AddFeedDialog subscribes with valid url_key, folder, poll override, and rejects dupes",
          "[dialogs_and_views][add_feed_dialog]") {
    StorageFixture fixture;
    const qint64 folderId = addFolder(fixture, QStringLiteral("Tech"));

    ui::AddFeedDialog dialog(makeContext(fixture));
    REQUIRE(waitUntil([&] {
        dialog.setFolderId(folderId);
        return dialog.selectedFolderId() == folderId;
    }));

    dialog.setInitialUrl(QStringLiteral("https://Example.COM/rss.xml"));
    dialog.setPollIntervalOverride(15);

    QSignalSpy subscribed(&dialog, &ui::AddFeedDialog::feedSubscribed);
    dialog.subscribe();
    REQUIRE(waitUntil([&] { return subscribed.count() == 1; }));

    const qint64 feedId = subscribed.takeFirst().at(0).toLongLong();
    const Feed saved = fixture.feed(feedId);
    CHECK(saved.urlKey == QStringLiteral("https://example.com/rss.xml"));
    CHECK(saved.folderId == folderId);
    CHECK(saved.pollIntervalMinutes == 15);

    // Duplicate subscription reports already-subscribed and does not emit feedSubscribed.
    ui::AddFeedDialog dupDialog(makeContext(fixture));
    dupDialog.setInitialUrl(QStringLiteral("https://example.com/rss.xml"));
    QSignalSpy dupSpy(&dupDialog, &ui::AddFeedDialog::feedSubscribed);
    dupDialog.subscribe();
    REQUIRE(waitUntil([&] { return dupDialog.statusText().contains(QStringLiteral("already")); }));
    CHECK(dupSpy.isEmpty());
}

// ---- T4.5b: ImportReportDialog + OpmlIoController

TEST_CASE("OPML import report retries only failed items and OPML export re-imports cleanly",
          "[dialogs_and_views][opml_ui]") {
    StorageFixture fixture;
    Feed existing;
    existing.url = QStringLiteral("https://dup.example/feed");
    existing.title = QStringLiteral("Existing");
    fixture.addFeed(existing);

    const QByteArray opml = R"(<?xml version="1.0" encoding="UTF-8"?>
<opml version="2.0">
  <head><title>Export</title></head>
  <body>
    <outline text="L1">
      <outline text="L2">
        <outline text="L3">
          <outline text="Good Feed" type="rss" xmlUrl="https://good.example/rss"/>
          <outline text="Dup Feed" type="rss" xmlUrl="https://dup.example/feed"/>
          <outline text="Bad Scheme" type="rss" xmlUrl="ftp://bad.example/rss"/>
        </outline>
      </outline>
    </outline>
  </body>
</opml>)";

    services::OpmlService opmlService(fixture.engine());
    auto importFuture = opmlService.import(opml);
    REQUIRE(waitUntil([&] { return importFuture.isFinished(); }));
    const services::ImportReport report = importFuture.result();
    REQUIRE(report.ok());
    CHECK(report.importedCount == 1);
    CHECK(report.skippedDuplicateCount == 1);
    REQUIRE(report.failedItems.size() == 1);

    ui::ImportReportDialog reportDialog(report, &opmlService);
    reportDialog.setFailedItemUrl(0, QStringLiteral("https://fixed.example/rss"));
    QSignalSpy retried(&reportDialog, &ui::ImportReportDialog::retryCompleted);
    reportDialog.retryFailed();
    REQUIRE(waitUntil([&] { return retried.count() == 1; }));

    CHECK(reportDialog.report().importedCount == 2);
    CHECK(reportDialog.report().failedItems.isEmpty());

    // Export via OpmlIoController and re-import into a fresh database.
    const QString exportPath = fixture.filePath(QStringLiteral("exported.opml"));
    ui::OpmlIoController io(opmlService);
    QSignalSpy exported(&io, &ui::OpmlIoController::exportFinished);
    io.exportToPath(exportPath);
    REQUIRE(waitUntil([&] { return exported.count() == 1; }));
    const auto exportReport = exported.takeFirst().at(0).value<services::ExportReport>();
    CHECK(exportReport.ok());
    CHECK(exportReport.feedCount == 3);

    StorageFixture freshFixture;
    services::OpmlService freshOpml(freshFixture.engine());
    ui::OpmlIoController freshIo(freshOpml);
    QSignalSpy reimported(&freshIo, &ui::OpmlIoController::importFinished);
    freshIo.importFromPath(exportPath, nullptr, false);
    REQUIRE(waitUntil([&] { return reimported.count() == 1; }));
    const auto roundTrip = reimported.takeFirst().at(0).value<services::ImportReport>();
    CHECK(roundTrip.ok());
    CHECK(roundTrip.importedCount == 3);
    CHECK(roundTrip.failedItems.isEmpty());
}

// ---- T5.6c: FeedSettingsDialog, FeedDiagnosticsDialog, LicensesDialog

TEST_CASE("FeedSettingsDialog saves poll override, unlimited retention, notify, and feed tags",
          "[dialogs_and_views][feed_dialogs]") {
    StorageFixture fixture;
    const qint64 folderId = addFolder(fixture, QStringLiteral("Daily"));
    Feed feed;
    feed.url = QStringLiteral("https://settings.example/rss");
    feed.title = QStringLiteral("Publisher Name");
    feed.etag = QStringLiteral("\"etag-keep\"");
    const qint64 feedId = fixture.addFeed(feed);

    const qint64 tagId = fixture.run([](storage::StorageContext& context) {
        qint64 id = 0;
        StorageFixture::check(
            storage::TagRepository(context.db).insert(QStringLiteral("Favorites"),
                                                      QStringLiteral("#336699"), &id));
        return id;
    });

    ui::FeedSettingsDialog dialog(feedId, makeContext(fixture));
    QSignalSpy loaded(&dialog, &ui::FeedSettingsDialog::loaded);
    REQUIRE(waitUntil([&] { return dialog.isLoaded(); }));

    dialog.setCustomTitle(QStringLiteral("My Feed"));
    dialog.setFolderId(folderId);
    dialog.setPollIntervalOverride(5);
    dialog.setRetentionOverride(0);
    dialog.setNotifyNew(false);
    dialog.setSelectedTagIds({tagId});

    QSignalSpy saved(&dialog, &ui::FeedSettingsDialog::saved);
    dialog.save();
    REQUIRE(waitUntil([&] { return saved.count() == 1; }));

    const Feed updated = fixture.feed(feedId);
    CHECK(updated.customTitle == QStringLiteral("My Feed"));
    CHECK(updated.folderId == folderId);
    CHECK(updated.pollIntervalMinutes == 5);
    CHECK(updated.retentionOverride == 0);
    CHECK_FALSE(updated.notifyNew);
    // Untouched fetch validator must survive save.
    CHECK(updated.etag == QStringLiteral("\"etag-keep\""));

    const QVector<Tag> savedTags = fixture.run([&](storage::StorageContext& context) {
        QVector<Tag> tags;
        StorageFixture::check(storage::LibraryRepository(context.db).feedTags(feedId, &tags));
        return tags;
    });
    REQUIRE(savedTags.size() == 1);
    CHECK(savedTags.first().id == tagId);
}

TEST_CASE("FeedDiagnosticsDialog renders 50 fetch_log rows and resets errors/disabled state",
          "[dialogs_and_views][feed_dialogs]") {
    StorageFixture fixture;
    Feed feed;
    feed.url = QStringLiteral("https://diag.example/rss");
    feed.title = QStringLiteral("Broken Feed");
    feed.errorCount = 4;
    feed.disabled = true;
    feed.lastError = QStringLiteral("HTTP 500");
    const qint64 feedId = fixture.addFeed(feed);

    fixture.run([&](storage::StorageContext& context) {
        storage::FetchLogRepository logs(context.db);
        for (int i = 0; i < 55; ++i) {
            storage::FetchLogEntry entry;
            entry.feedId = feedId;
            entry.startedAt = 1'700'000'000 + i * 60;
            entry.finishedAt = entry.startedAt + 2;
            entry.httpStatus = (i % 2 == 0) ? 200 : 0;
            entry.byteCount = (i % 2 == 0) ? 4096 : -1;
            entry.itemCount = 3;
            qint64 id = 0;
            StorageFixture::check(logs.insert(entry, &id));
        }
        return true;
    });

    ui::FeedDiagnosticsDialog dialog(feedId, makeContext(fixture));
    QSignalSpy loaded(&dialog, &ui::FeedDiagnosticsDialog::loaded);
    REQUIRE(waitUntil([&] { return loaded.count() >= 1; }));
    CHECK(dialog.fetchLogRowCount() == 50);

    dialog.setRedirectConflict(99, QStringLiteral("Canonical Feed"));
    dialog.addSlowRuleWarning(7, QStringLiteral("Heavy Regex"), 42);
    CHECK(dialog.slowRuleWarningCount() == 1);

    const qsizetype loadedBefore = loaded.count();
    dialog.resetErrorsAndFetchNow();
    REQUIRE(waitUntil([&] { return loaded.count() > loadedBefore; }));

    const Feed reset = fixture.feed(feedId);
    CHECK_FALSE(reset.disabled);
    CHECK(reset.errorCount == 0);

    // Toggling disabled persists back to storage.
    const qsizetype beforeDisable = loaded.count();
    QSignalSpy toggled(&dialog, &ui::FeedDiagnosticsDialog::disabledToggled);
    dialog.toggleDisabled();
    REQUIRE(waitUntil([&] { return toggled.count() == 1 && loaded.count() > beforeDisable; }));
    CHECK(fixture.feed(feedId).disabled);
}

TEST_CASE("LicensesDialog displays Tide version, Qt runtime version, and LGPLv3 notice",
          "[dialogs_and_views][feed_dialogs]") {
    ui::LicensesDialog dialog;
    const QString text = dialog.licenseText();
    CHECK(text.contains(QStringLiteral("LGPLv3")));
    CHECK(text.contains(QString::fromLatin1(qVersion())));
    CHECK(text.contains(QStringLiteral("MIT License")));
    CHECK(text.contains(QStringLiteral("Apache License")));
    CHECK(text.contains(QStringLiteral("Boost Software License")));
}

// ---- T6.6a: BriefingView

TEST_CASE("BriefingView groups 30 articles with starred first and undoable Mark Group Read",
          "[dialogs_and_views][briefing_view]") {
    StorageFixture fixture;
    const qint64 folderA = addFolder(fixture, QStringLiteral("FolderA"), std::nullopt, 0);
    const qint64 folderB = addFolder(fixture, QStringLiteral("FolderB"), std::nullopt, 1);

    QVector<qint64> feeds;
    for (int i = 0; i < 5; ++i) {
        Feed feed;
        feed.url = QStringLiteral("https://f%1.example/rss").arg(i);
        feed.title = QStringLiteral("Feed %1").arg(i);
        feed.folderId = (i < 3) ? folderA : folderB;
        feed.position = i;
        feeds.append(fixture.addFeed(feed));
    }

    qint64 starredInFeed0 = 0;
    for (int i = 0; i < 30; ++i) {
        const qint64 id = addArticle(fixture, feeds.at(i % 5), QStringLiteral("Post %1").arg(i),
                                     fixedNoon() - i * 60);
        if (i == 25) starredInFeed0 = id;  // Oldest article in Feed 0, starred to float first.
    }
    fixture.run([&](storage::StorageContext& context) {
        StorageFixture::check(
            storage::ArticleRepository(context.db).setStarred(starredInFeed0, true));
        return true;
    });

    const QString statePrefix = QStringLiteral("briefing_test_isolated");
    auto clearTestPrefix = [&] {
        QSettings settings;
        settings.beginGroup(statePrefix);
        settings.remove(QString());
        settings.endGroup();
    };
    clearTestPrefix();

    services::ArticleActions actions(fixture.engine(), fixture.settings());
    ui::BriefingView view(makeContext(fixture, &actions), [] { return fixedNoon(); });
    view.setStatePrefix(statePrefix);
    QSignalSpy loaded(&view, &ui::BriefingView::briefingLoaded);
    REQUIRE(waitUntil([&] { return loaded.count() >= 1; }));

    const services::Briefing& briefing = view.currentBriefing();
    CHECK(briefing.articleCount == 30);
    REQUIRE(briefing.sections.size() == 2);
    const services::BriefingGroup firstGroup = briefing.sections.at(0).groups.at(0);
    REQUIRE_FALSE(firstGroup.items.isEmpty());
    CHECK(firstGroup.items.first().id == starredInFeed0);

    // Collapse state persists across view instances and keyboard navigation skips collapsed rows.
    view.setGroupCollapsed(firstGroup.key, true);
    CHECK(view.isGroupCollapsed(firstGroup.key));
    {
        QSignalSpy activated(&view, &ui::BriefingView::articleActivated);
        QTest::keyClick(&view, Qt::Key_Down);
        CHECK(view.focusedArticleIndex() >= static_cast<int>(firstGroup.items.size()));
        QTest::keyClick(&view, Qt::Key_Return);
        REQUIRE(activated.count() == 1);
        CHECK_FALSE(firstGroup.articleIds().contains(activated.takeFirst().at(0).toLongLong()));
    }
    ui::BriefingView secondView(makeContext(fixture, &actions), [] { return fixedNoon(); });
    secondView.setStatePrefix(statePrefix);
    CHECK(secondView.isGroupCollapsed(firstGroup.key));

    // Mark group read is undoable via ArticleActions.
    QSignalSpy readChanged(&actions, &services::ArticleActions::readStateChanged);
    view.markGroupRead(firstGroup.key);
    REQUIRE(waitUntil([&] { return readChanged.count() >= 1; }));
    CHECK(actions.canUndo());

    actions.undo();
    REQUIRE(waitUntil([&] { return readChanged.count() >= 2; }));

    clearTestPrefix();
}

// ---- T6.6a: DashboardView

TEST_CASE("DashboardView renders 6 widgets with span=3, persists reorder, and handles deleted tag",
          "[dialogs_and_views][dashboard_view]") {
    StorageFixture fixture;
    const qint64 tagId = fixture.run([](storage::StorageContext& context) {
        StorageFixture::check(storage::DashboardRepository(context.db).markSeeded());
        qint64 id = 0;
        StorageFixture::check(
            storage::TagRepository(context.db).insert(QStringLiteral("Ephemeral"), {}, &id));
        return id;
    });

    ui::DashboardView view(makeContext(fixture), [] { return fixedNoon(); });
    QSignalSpy loaded(&view, &ui::DashboardView::snapshotLoaded);
    view.resize(1000, 700);
    view.show();
    QCoreApplication::processEvents();
    REQUIRE(waitUntil([&] { return loaded.count() >= 1; }));
    CHECK(view.cardCount() == 0);

    const auto addAndWait = [&](const services::DashboardSource& src, const QString& title,
                                int span) {
        const qsizetype before = loaded.count();
        view.addCard(src, title, span, 10);
        REQUIRE(waitUntil([&] { return loaded.count() > before; }));
    };

    addAndWait({storage::DashboardWidgetKind::SmartView, 0, QStringLiteral("unread")}, {}, 1);
    addAndWait({storage::DashboardWidgetKind::SmartView, 0, QStringLiteral("today")}, {}, 1);
    addAndWait({storage::DashboardWidgetKind::SmartView, 0, QStringLiteral("starred")}, {}, 1);
    addAndWait({storage::DashboardWidgetKind::SmartView, 0, QStringLiteral("all")},
               QStringLiteral("Wide All"), 3);
    addAndWait({storage::DashboardWidgetKind::Tag, tagId, {}}, QStringLiteral("My Tag"), 1);
    addAndWait({storage::DashboardWidgetKind::SmartView, 0, QStringLiteral("unread")},
               QStringLiteral("Extra"), 1);

    REQUIRE(view.cardCount() == 6);
    CHECK(view.gridColumnCount() == 3);
    const qint64 wideId = view.currentSnapshot().cards.at(3).widget.id;
    CHECK(view.placedColumnSpan(wideId) == 3);

    // Responsive column layout adapts to narrower viewports and clamps wide card spans.
    view.resize(700, 700);
    QCoreApplication::processEvents();
    CHECK(view.gridColumnCount() == 2);
    CHECK(view.placedColumnSpan(wideId) == 2);
    view.resize(400, 700);
    QCoreApplication::processEvents();
    CHECK(view.gridColumnCount() == 1);
    CHECK(view.placedColumnSpan(wideId) == 1);
    view.resize(1000, 700);
    QCoreApplication::processEvents();
    CHECK(view.gridColumnCount() == 3);
    CHECK(view.placedColumnSpan(wideId) == 3);

    // Reorder persists across a fresh DashboardView instance.
    QVector<qint64> reversed;
    for (int i = view.cardCount() - 1; i >= 0; --i) {
        reversed.append(view.currentSnapshot().cards.at(i).widget.id);
    }
    const qsizetype beforeReorder = loaded.count();
    view.reorderCards(reversed);
    REQUIRE(waitUntil([&] { return loaded.count() > beforeReorder; }));

    // Delete the tag and reload in a fresh view: degraded card reports missing source cleanly.
    fixture.run([&](storage::StorageContext& context) {
        StorageFixture::check(storage::TagRepository(context.db).remove(tagId));
        return true;
    });

    ui::DashboardView reopened(makeContext(fixture), [] { return fixedNoon(); });
    reopened.resize(1000, 700);
    QSignalSpy reopenedLoaded(&reopened, &ui::DashboardView::snapshotLoaded);
    REQUIRE(waitUntil([&] { return reopenedLoaded.count() >= 1; }));
    REQUIRE(reopened.cardCount() == 6);
    CHECK(reopened.currentSnapshot().cards.first().widget.id == reversed.first());

    bool foundDegraded = false;
    for (const services::DashboardCard& card : reopened.currentSnapshot().cards) {
        if (!card.sourceExists) {
            foundDegraded = true;
            ui::DashboardCardWidget* cardWidget = reopened.cardWidget(card.widget.id);
            REQUIRE(cardWidget != nullptr);
            CHECK(cardWidget->missingSourceText().contains(QStringLiteral("no longer exists")));
        }
    }
    CHECK(foundDegraded);
}

TEST_CASE("DashboardView seeds 4 starter cards on first run",
          "[dialogs_and_views][dashboard_view]") {
    StorageFixture fixture;
    ui::DashboardView view(makeContext(fixture), [] { return fixedNoon(); });
    QSignalSpy loaded(&view, &ui::DashboardView::snapshotLoaded);
    REQUIRE(waitUntil([&] { return loaded.count() >= 1; }));
    CHECK(view.cardCount() == 4);
}
