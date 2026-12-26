#include <catch2/catch_test_macros.hpp>

#include <QAbstractButton>
#include <QAction>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QSignalSpy>
#include <QSplitter>
#include <QStackedWidget>
#include <QTest>

#include "core/discovery_links.h"
#include "core/settings_schema.h"
#include "net/http_fetcher.h"
#include "platform/interfaces/keychain_bridge.h"
#include "services/ai_service.h"
#include "services/article_actions.h"
#include "services/feed_finder.h"
#include "services/library.h"
#include "services/opml_service.h"
#include "services/outbox_worker.h"
#include "services/publish_service.h"
#include "services/sources/source_registry.h"
#include "services/sync_service.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/rule_repository.h"
#include "support/storage_fixture.h"
#include "ui/app_context.h"
#include "ui/article_pane.h"
#include "ui/list/article_list_view.h"
#include "ui/reader/notes_drawer.h"
#include "ui/reader_pane.h"
#include "ui/rules/rules_window.h"
#include "ui/settings/settings_page.h"
#include "ui/shell/discover_page.h"
#include "ui/shell/icon_rail.h"
#include "ui/shell/main_window.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/search_field.h"
#include "ui/widgets/tab_strip.h"
#include "ui/widgets/toast.h"

namespace tide {
namespace {

bool waitUntil(const std::function<bool()>& pred, int timeoutMs = 4000) {
    QElapsedTimer timer;
    timer.start();
    while (!pred()) {
        if (timer.elapsed() > timeoutMs) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QTest::qWait(10);
    }
    return true;
}

class StubKeychain final : public platform::IKeychainBridge {
public:
    bool setSecret(const QString& k, const QString& v, QString*) override {
        map_.insert(k, v);
        return true;
    }
    std::optional<QString> getSecret(const QString& k, QString*) const override {
        return map_.contains(k) ? std::optional<QString>(map_.value(k)) : std::nullopt;
    }
    bool deleteSecret(const QString& k, QString*) override {
        map_.remove(k);
        return true;
    }

private:
    QHash<QString, QString> map_;
};

Feed makeFeed(const QString& url, const QString& title) {
    Feed f;
    f.url = url;
    f.title = title;
    return f;
}

qint64 addArticle(test::StorageFixture& sf, qint64 feedId, const QString& guid,
                  const QString& title, const QString& text, qint64 publishedAt,
                  bool hidden = false) {
    return sf.run([&](storage::StorageContext& ctx) {
        storage::ArticleRepository repo(ctx.db);
        storage::IngestArticle a;
        a.guid = guid;
        a.url = QStringLiteral("https://example.com/") + guid;
        a.title = title;
        a.summary = text;
        a.contentHtml = QStringLiteral("<p>") + text + QStringLiteral("</p>");
        a.contentText = text;
        a.wordCount = 20;
        a.hash = guid;
        a.publishedAt = publishedAt;
        a.actions.hide = hidden;
        storage::UpsertOutcome out;
        test::StorageFixture::check(repo.upsert(feedId, a, publishedAt, 0, &out));
        return out.id;
    });
}

}  // namespace

TEST_CASE("ArticlePane loads articles, skips sticky headers on next, and supports Mark All Read undo",
          "[ui_shell]") {
    test::StorageFixture sf;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const qint64 feedId =
        sf.addFeed(makeFeed(QStringLiteral("https://example.com/rss"), QStringLiteral("Daily Tech")));
    const qint64 a1 =
        addArticle(sf, feedId, QStringLiteral("a1"), QStringLiteral("First Story"),
                   QStringLiteral("Alpha body text"), now - 60);
    const qint64 a2 =
        addArticle(sf, feedId, QStringLiteral("a2"), QStringLiteral("Second Story"),
                   QStringLiteral("Beta body text"), now - 120);

    services::ArticleActions actions(sf.engine(), sf.settings());
    ui::ThemeManager theme(sf.settings());

    ui::AppContext ctx;
    ctx.engine = &sf.engine();
    ctx.settings = &sf.settings();
    ctx.articleActions = &actions;
    ctx.theme = &theme;

    ui::ArticlePane pane(ctx);
    pane.resize(320, 600);
    pane.show();

    ui::ArticlePage page;
    page.scope = Scope::all();
    pane.showPage(page);

    auto* view = pane.findChild<ui::ArticleListView*>(QStringLiteral("articlePane.list"));
    REQUIRE(view != nullptr);
    REQUIRE(waitUntil([&] { return view->model() != nullptr && view->model()->rowCount() >= 3; }));

    // selectNext() skips the day header and opens the newest article (a1).
    QSignalSpy openedSpy(&pane, &ui::ArticlePane::articleActivated);
    pane.selectNext();
    REQUIRE(waitUntil([&] { return openedSpy.count() == 1; }));
    CHECK(openedSpy.at(0).at(0).toLongLong() == a1);

    // Mark All Read marks remaining unread (a2) and offers undo via Toast.
    // Wait for undoAvailable (not canUndo(), which selectNext's markOpened(a1) already sets).
    QSignalSpy undoSpy(&actions, &services::ArticleActions::undoAvailable);
    pane.markAllRead();
    REQUIRE(waitUntil([&] { return undoSpy.count() == 1; }));
    actions.undo();
    REQUIRE(waitUntil([&] {
        return sf.run([&](storage::StorageContext& c) {
            ArticleDetail d;
            bool found = false;
            storage::ArticleRepository(c.db).detail(a2, &d, &found);
            return found && !d.isRead;
        });
    }));
}

TEST_CASE("The Unread tab says how many posts are unread", "[ui_shell]") {
    test::StorageFixture sf;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const qint64 feedId = sf.addFeed(
        makeFeed(QStringLiteral("https://example.com/rss"), QStringLiteral("Daily Tech")));
    const qint64 first = addArticle(sf, feedId, QStringLiteral("u1"), QStringLiteral("One"),
                                    QStringLiteral("Alpha"), now - 60);
    addArticle(sf, feedId, QStringLiteral("u2"), QStringLiteral("Two"), QStringLiteral("Beta"),
               now - 120);

    services::ArticleActions actions(sf.engine(), sf.settings());
    ui::ThemeManager theme(sf.settings());
    ui::AppContext ctx;
    ctx.engine = &sf.engine();
    ctx.settings = &sf.settings();
    ctx.articleActions = &actions;
    ctx.theme = &theme;

    ui::ArticlePane pane(ctx);
    ui::ArticlePage page;
    page.scope = Scope::all();
    pane.showPage(page);
    const auto* tabs = pane.findChild<ui::TabStrip*>(QStringLiteral("articlePane.tabs"));
    REQUIRE(tabs != nullptr);
    CHECK(waitUntil([&] { return tabs->tabText(1) == QStringLiteral("Unread (2)"); }));
    actions.markRead({first});
    CHECK(waitUntil([&] { return tabs->tabText(1) == QStringLiteral("Unread (1)"); }));
}

TEST_CASE("Mark all read floats in the bottom corner of the list", "[ui_shell]") {
    test::StorageFixture sf;
    const qint64 feedId = sf.addFeed(
        makeFeed(QStringLiteral("https://example.com/rss"), QStringLiteral("Daily Tech")));
    addArticle(sf, feedId, QStringLiteral("m1"), QStringLiteral("One"), QStringLiteral("Alpha"),
               QDateTime::currentSecsSinceEpoch() - 60);
    ui::ThemeManager theme(sf.settings());
    ui::AppContext ctx;
    ctx.engine = &sf.engine();
    ctx.settings = &sf.settings();
    ctx.theme = &theme;

    ui::ArticlePane pane(ctx);
    pane.resize(320, 200);
    ui::ArticlePage page;
    page.scope = Scope::all();
    pane.showPage(page);
    pane.show();
    pane.resize(320, 700);
    const auto* button = pane.findChild<QWidget*>(QStringLiteral("articlePane.markAllRead"));
    REQUIRE(button != nullptr);
    CHECK(waitUntil([&] {
        const QWidget* area = button->parentWidget();
        return button->geometry().bottom() == area->height() - 17
               && button->geometry().right() == area->width() - 17;
    }));
}

TEST_CASE("ReaderPane opens articles, honors AI kill switch, and autosaves notes", "[ui_shell]") {
    test::StorageFixture sf;
    net::HttpFetcher fetcher;
    StubKeychain keychain;
    services::AiService ai(sf.engine(), fetcher, sf.settings(), keychain);
    services::ArticleActions actions(sf.engine(), sf.settings());
    ui::ThemeManager theme(sf.settings());

    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const qint64 feedId =
        sf.addFeed(makeFeed(QStringLiteral("https://example.com/rss"), QStringLiteral("Reader Feed")));
    const qint64 a1 =
        addArticle(sf, feedId, QStringLiteral("r1"), QStringLiteral("Deep Dive"),
                   QStringLiteral("Detailed sanitized article body."), now - 30);

    ui::AppContext ctx;
    ctx.engine = &sf.engine();
    ctx.settings = &sf.settings();
    ctx.articleActions = &actions;
    ctx.ai = &ai;
    ctx.theme = &theme;

    sf.settings().set(QStringLiteral("ai.enabled"), false);
    ui::ReaderPane reader(ctx);
    reader.resize(700, 600);
    reader.show();

    auto* aiBtn = reader.findChild<ui::IconButton*>(QStringLiteral("reader.aiButton"));
    REQUIRE(aiBtn != nullptr);
    CHECK_FALSE(aiBtn->isVisible());

    reader.showArticle(a1);
    REQUIRE(waitUntil([&] {
        auto* browser = reader.findChild<QWidget*>(QStringLiteral("reader.browser"));
        return browser != nullptr && browser->isVisible();
    }));

    // Enabling AI reveals the button; disabling hides it again (kill switch).
    sf.settings().set(QStringLiteral("ai.enabled"), true);
    CHECK(waitUntil([&] { return aiBtn->isVisible(); }));
    sf.settings().set(QStringLiteral("ai.enabled"), false);
    CHECK(waitUntil([&] { return !aiBtn->isVisible(); }));

    // Toggle notes drawer, type a note, verify persistence.
    reader.toggleNotes();
    auto* notes = reader.findChild<ui::NotesDrawer*>(QStringLiteral("reader.notes"));
    REQUIRE(notes != nullptr);
    CHECK(notes->isVisible());
    auto* editor = notes->findChild<QPlainTextEdit*>();
    REQUIRE(editor != nullptr);
    editor->setPlainText(QStringLiteral("Remember this architecture note"));
    notes->flush();

    REQUIRE(waitUntil([&] {
        return sf.run([&](storage::StorageContext& c) {
            ArticleDetail d;
            bool found = false;
            storage::ArticleRepository(c.db).detail(a1, &d, &found);
            return found && d.note == QStringLiteral("Remember this architecture note");
        });
    }));
}

TEST_CASE("MainWindow, SettingsPage, RulesWindow and T8.3 accessibility coverage", "[ui_shell]") {
    test::StorageFixture sf;
    net::HttpFetcher fetcher;
    StubKeychain keychain;
    core::DiscoveryLinkExtractor links;
    services::FeedFinder finder(fetcher, links);
    services::SourceRegistry sources(fetcher, &keychain);
    services::ArticleActions actions(sf.engine(), sf.settings());
    services::Library library(sf.engine(), nullptr);
    services::OpmlService opml(sf.engine());
    services::OutboxWorker outbox(sf.engine(), fetcher, sf.settings(), &keychain);
    services::PublishService publish(sf.engine());
    services::SyncService sync(sf.engine(), fetcher, sf.settings(), &keychain);
    services::AiService ai(sf.engine(), fetcher, sf.settings(), keychain);
    ui::ThemeManager theme(sf.settings());

    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const qint64 feedId =
        sf.addFeed(makeFeed(QStringLiteral("https://example.com/rss"), QStringLiteral("Main Feed")));
    const qint64 artId =
        addArticle(sf, feedId, QStringLiteral("m1"), QStringLiteral("Welcome to Tide"),
                   QStringLiteral("Body content"), now - 10);
    addArticle(sf, feedId, QStringLiteral("h1"), QStringLiteral("Hidden Post"),
               QStringLiteral("Hidden body"), now - 20, true);

    ui::AppContext ctx;
    ctx.engine = &sf.engine();
    ctx.settings = &sf.settings();
    ctx.fetcher = &fetcher;
    ctx.feedFinder = &finder;
    ctx.articleActions = &actions;
    ctx.library = &library;
    ctx.opml = &opml;
    ctx.sources = &sources;
    ctx.outbox = &outbox;
    ctx.publish = &publish;
    ctx.sync = &sync;
    ctx.ai = &ai;
    ctx.keychain = &keychain;
    ctx.theme = &theme;

    ui::MainWindow window(ctx);
    window.show();

    // Rail tab switching.
    window.switchTab(ui::RailTab::Feeds);
    CHECK(window.iconRail()->currentTab() == ui::RailTab::Feeds);
    window.switchTab(ui::RailTab::Discover);
    CHECK(window.iconRail()->currentTab() == ui::RailTab::Discover);
    // Both columns of source cards fit the narrowest list pane.
    auto* discover = window.findChild<QWidget*>(QStringLiteral("discoverPage"));
    REQUIRE(discover != nullptr);
    auto* cards = discover->findChild<QScrollArea*>();
    REQUIRE(cards != nullptr);
    CHECK(cards->widget()->minimumSizeHint().width() <= 250);
    window.switchTab(ui::RailTab::Settings);
    CHECK(window.iconRail()->currentTab() == ui::RailTab::Settings);

    // SettingsPage opens every sub-section including AI kill-switch section and About licenses.
    ui::SettingsPage* settings = window.settingsPage();
    REQUIRE(settings != nullptr);
    for (const char* sec :
         {"shortcuts", "data", "integrations", "publishing", "ai", "sync", "assistant", "about"}) {
        settings->openSection(QLatin1String(sec));
        CHECK(settings->currentSection() == QLatin1String(sec));
    }
    auto* licenses = settings->findChild<QPlainTextEdit*>(QStringLiteral("about.licenses"));
    REQUIRE(licenses != nullptr);
    CHECK(licenses->toPlainText().contains(QStringLiteral("libxml2")));
    CHECK(licenses->toPlainText().contains(QStringLiteral("lexbor")));

    // AI config group respects kill switch in Settings.
    sf.settings().set(QStringLiteral("ai.enabled"), false);
    settings->openSection(QStringLiteral("ai"));
    auto* aiCfg = settings->findChild<QWidget*>(QStringLiteral("ai.configGroup"));
    REQUIRE(aiCfg != nullptr);
    CHECK_FALSE(aiCfg->isVisible());
    sf.settings().set(QStringLiteral("ai.enabled"), true);
    CHECK(waitUntil([&] { return aiCfg->isVisible(); }));
    sf.settings().set(QStringLiteral("ai.enabled"), false);

    // Deep-link activation and offline banner.
    window.openDeepLink(QStringLiteral("tide://article/%1").arg(artId));
    window.setOffline(true);
    auto* banner = window.findChild<QLabel*>(QStringLiteral("mainWindow.offlineBanner"));
    REQUIRE(banner != nullptr);
    CHECK(banner->isVisible());
    window.setOffline(false);
    CHECK_FALSE(banner->isVisible());

    // All 24 shortcut commands exist on MainWindow.
    for (const core::ShortcutDefault& def : core::SettingsSchema::shortcutDefaults()) {
        auto* act = window.findChild<QAction*>(QStringLiteral("cmd.") + def.commandId);
        INFO("command " << def.commandId.toStdString());
        REQUIRE(act != nullptr);
        CHECK_FALSE(act->text().isEmpty());
    }

    // T8.3 Accessibility: primary landmarks and rail controls carry non-empty accessible names.
    CHECK_FALSE(window.accessibleName().isEmpty());
    CHECK_FALSE(window.iconRail()->accessibleName().isEmpty());
    CHECK_FALSE(window.readerPane()->accessibleName().isEmpty());
    CHECK_FALSE(window.activeArticlePane()->accessibleName().isEmpty());
    for (const char* railId : {"rail.home", "rail.feeds", "rail.discover", "rail.settings"}) {
        auto* btn = window.iconRail()->findChild<QAbstractButton*>(QLatin1String(railId));
        REQUIRE(btn != nullptr);
        CHECK_FALSE(btn->accessibleName().isEmpty());
    }

    // Briefing & Dashboard open full-width in contentStack, and re-clicking the active Home
    // rail button returns to the Home splitter view.
    window.switchTab(ui::RailTab::Home);
    auto* contentStack = window.findChild<QStackedWidget*>(QStringLiteral("mainWindow.contentStack"));
    auto* splitter = window.findChild<QSplitter*>(QStringLiteral("mainWindow.splitter"));
    REQUIRE(contentStack != nullptr);
    REQUIRE(splitter != nullptr);
    REQUIRE(contentStack->currentWidget() == splitter);

    auto* briefingAct = window.findChild<QAction*>(QStringLiteral("cmd.view_briefing"));
    REQUIRE(briefingAct != nullptr);
    briefingAct->trigger();
    QCoreApplication::processEvents();
    auto* briefingView = window.findChild<QWidget*>(QStringLiteral("mainWindow.briefingView"));
    REQUIRE(briefingView != nullptr);
    CHECK(contentStack->currentWidget() == briefingView);
    CHECK(briefingView->width() >= splitter->width());

    auto* dashboardAct = window.findChild<QAction*>(QStringLiteral("cmd.view_dashboard"));
    REQUIRE(dashboardAct != nullptr);
    dashboardAct->trigger();
    QCoreApplication::processEvents();
    auto* dashboardView = window.findChild<QWidget*>(QStringLiteral("mainWindow.dashboardView"));
    REQUIRE(dashboardView != nullptr);
    CHECK(contentStack->currentWidget() == dashboardView);
    CHECK(dashboardView->width() >= splitter->width());

    auto* homeBtn = window.iconRail()->findChild<QAbstractButton*>(QStringLiteral("rail.home"));
    REQUIRE(homeBtn != nullptr);
    CHECK(window.iconRail()->currentTab() == ui::RailTab::Home);
    homeBtn->click();
    QCoreApplication::processEvents();
    CHECK(contentStack->currentWidget() == splitter);

    // RulesWindow constructs cleanly and can unhide hidden posts.
    ui::RulesWindow rulesDlg(ctx);
    rulesDlg.show();
    QCoreApplication::processEvents();
}

}  // namespace tide
