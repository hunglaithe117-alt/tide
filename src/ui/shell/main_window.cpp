#include "ui/shell/main_window.h"

#include <QAction>
#include <QCloseEvent>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QSettings>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QUrl>
#include <QVBoxLayout>

#include "core/settings_schema.h"
#include "platform/interfaces/dock_badge_bridge.h"
#include "services/article_actions.h"
#include "services/fetch_scheduler.h"
#include "services/ingest_pipeline.h"
#include "services/library.h"
#include "services/settings_store.h"
#include "storage/repositories/saved_search_repository.h"
#include "storage/storage_engine.h"
#include "ui/article_pane.h"
#include "ui/dialogs/add_feed_dialog.h"
#include "ui/dialogs/feed_settings_dialog.h"
#include "ui/dialogs/opml_io_dialog.h"
#include "ui/reader_pane.h"
#include "ui/settings/settings_page.h"
#include "ui/shell/discover_page.h"
#include "ui/shell/feeds_list_page.h"
#include "ui/theme.h"
#include "ui/views/briefing_view.h"
#include "ui/views/dashboard_view.h"
#include "ui/widgets/accessibility.h"

namespace tide::ui {
namespace {

const QString kGeometryKey = QStringLiteral("window/geometry");
const QString kSplitterKey = QStringLiteral("window/splitter");

}  // namespace

MainWindow::MainWindow(const AppContext& context, QWidget* parent)
    : QMainWindow(parent), context_(context) {
    setWindowTitle(QStringLiteral("Tide"));
    setObjectName(QStringLiteral("mainWindow"));
    setAccessibleName(tr("Tide RSS Reader"));
    resize(1180, 760);

    // Before any child takes its copy of the context.
    if (context_.ingest != nullptr && context_.activity == nullptr) {
        context_.activity = new IngestActivity(this);
        connect(context_.ingest, &services::IngestPipeline::rulesMatched, context_.activity,
                &IngestActivity::recordMatches);
        connect(context_.ingest, &services::IngestPipeline::ruleSlow, context_.activity,
                &IngestActivity::recordSlowRule);
    }

    auto* central = new QWidget(this);
    auto* outer = new QVBoxLayout(central);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    offlineBanner_ = new QLabel(tr("Offline — showing saved posts"), central);
    offlineBanner_->setObjectName(QStringLiteral("mainWindow.offlineBanner"));
    offlineBanner_->setAlignment(Qt::AlignCenter);
    offlineBanner_->setContentsMargins(8, 6, 8, 6);
    offlineBanner_->setVisible(false);
    outer->addWidget(offlineBanner_);

    auto* body = new QWidget(central);
    auto* bodyLayout = new QHBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(0);

    rail_ = new IconRail(context_.theme, body);
    bodyLayout->addWidget(rail_);

    contentStack_ = new QStackedWidget(body);
    contentStack_->setObjectName(QStringLiteral("mainWindow.contentStack"));

    splitter_ = new QSplitter(Qt::Horizontal, contentStack_);
    splitter_->setObjectName(QStringLiteral("mainWindow.splitter"));
    splitter_->setHandleWidth(1);

    // Zone 2: List pane stack (Home / Feeds+drilldown / Discover / Settings).
    listStack_ = new QStackedWidget(splitter_);
    listStack_->setMinimumWidth(260);
    listStack_->setObjectName(QStringLiteral("mainWindow.listStack"));

    homePane_ = new ArticlePane(context_, listStack_);
    homePane_->setObjectName(QStringLiteral("mainWindow.homePane"));
    ArticlePage homePage;
    homePage.scope = Scope::all();
    homePane_->showPage(homePage);
    listStack_->addWidget(homePane_);

    feedsStack_ = new QStackedWidget(listStack_);
    feedsList_ = new FeedsListPage(context_, feedsStack_);
    feedDetailPane_ = new ArticlePane(context_, feedsStack_);
    feedsStack_->addWidget(feedsList_);
    feedsStack_->addWidget(feedDetailPane_);
    listStack_->addWidget(feedsStack_);

    discoverPage_ = new DiscoverPage(context_, listStack_);
    listStack_->addWidget(discoverPage_);

    settingsPage_ = new SettingsPage(context_, listStack_);
    listStack_->addWidget(settingsPage_);

    // Zone 3: Reader pane.
    reader_ = new ReaderPane(context_, splitter_);

    splitter_->addWidget(listStack_);
    splitter_->addWidget(reader_);
    splitter_->setStretchFactor(0, 0);
    splitter_->setStretchFactor(1, 1);
    splitter_->setSizes({310, 830});
    leftZone_ = listStack_;

    contentStack_->addWidget(splitter_);
    contentStack_->setCurrentWidget(splitter_);
    bodyLayout->addWidget(contentStack_, 1);
    outer->addWidget(body, 1);
    setCentralWidget(central);

    // Rail navigation (tabClicked handles re-clicking the active tab to leave aux views).
    connect(rail_, &IconRail::tabChanged, this, &MainWindow::activateTab);
    connect(rail_, &IconRail::tabClicked, this, &MainWindow::activateTab);

    // Feed drill-down & article activation.
    connect(feedsList_, &FeedsListPage::pageSelected, this, [this](const ArticlePage& page) {
        feedDetailPane_->showPage(page);
        feedsStack_->setCurrentWidget(feedDetailPane_);
    });
    connect(feedDetailPane_, &ArticlePane::backRequested, this,
            [this] { feedsStack_->setCurrentWidget(feedsList_); });
    connect(feedDetailPane_, &ArticlePane::editRequested, this, &MainWindow::editFeedPage);
    connect(homePane_, &ArticlePane::articleActivated, reader_, &ReaderPane::showArticle);
    connect(feedDetailPane_, &ArticlePane::articleActivated, reader_, &ReaderPane::showArticle);
    connect(discoverPage_, &DiscoverPage::feedSubscribed, this, [this](qint64) {
        feedsList_->reload();
    });

    // Reader controls back to list.
    connect(reader_, &ReaderPane::toggleListRequested, this, &MainWindow::toggleLeftPanes);
    connect(reader_, &ReaderPane::nextRequested, this, [this] {
        if (ArticlePane* pane = activeArticlePane()) pane->selectNext();
    });

    // Dock badge unread count sync.
    connect(feedsList_, &FeedsListPage::totalUnreadChanged, this, &MainWindow::updateDockBadge);

    setupMenusAndShortcuts();
    applyShortcutBindings();

    for (ArticlePane* pane : {homePane_, feedDetailPane_}) {
        connect(pane, &ArticlePane::addFeedRequested, commandActions_.value(QStringLiteral("add_feed")),
                &QAction::trigger);
        connect(pane, &ArticlePane::importOpmlRequested, commandActions_.value(QStringLiteral("import_opml")),
                &QAction::trigger);
    }
    connect(feedsList_, &FeedsListPage::addFeedRequested,
            commandActions_.value(QStringLiteral("add_feed")), &QAction::trigger);
    connect(feedsList_, &FeedsListPage::importOpmlRequested,
            commandActions_.value(QStringLiteral("import_opml")), &QAction::trigger);
    restoreWindowState();
    orderFocusByLayout(central);

    if (context_.settings != nullptr) {
        connect(context_.settings, &services::SettingsStore::settingChanged, this,
                [this](const QString& key) {
                    if (key.startsWith(QLatin1String("shortcuts."))) {
                        applyShortcutBindings();
                    } else if (key == QLatin1String("notifications.dock_badge")) {
                        feedsList_->reload();
                    }
                });
    }
}

MainWindow::~MainWindow() {
    saveWindowState();
}

void MainWindow::closeEvent(QCloseEvent* event) {
    saveWindowState();
    QMainWindow::closeEvent(event);
}

void MainWindow::showEvent(QShowEvent* event) {
    shown_ = true;
    QMainWindow::showEvent(event);
}

void MainWindow::restoreWindowState() {
    const QSettings settings;
    restoreGeometry(settings.value(kGeometryKey).toByteArray());
    splitter_->restoreState(settings.value(kSplitterKey).toByteArray());
}

void MainWindow::saveWindowState() {
    if (!shown_) return;
    QSettings settings;
    settings.setValue(kGeometryKey, saveGeometry());
    // With the list hidden the splitter says nothing about its width; it was saved on hiding.
    if (!leftHidden_) settings.setValue(kSplitterKey, splitter_->saveState());
}

void MainWindow::refreshInView() {
    if (context_.scheduler == nullptr) return;
    const Scope& shown = activeArticlePane()->page().scope;
    if (contentStack_->currentWidget() == splitter_ && shown.kind == Scope::Kind::Feed) {
        context_.scheduler->refresh({shown.id});
    } else {
        context_.scheduler->refreshAll();
    }
}

ArticlePane* MainWindow::activeArticlePane() const {
    if (listStack_->currentWidget() == feedsStack_
        && feedsStack_->currentWidget() == feedDetailPane_) {
        return feedDetailPane_;
    }
    return homePane_;
}

void MainWindow::setOffline(bool offline) {
    offlineBanner_->setVisible(offline);
    if (context_.scheduler != nullptr) context_.scheduler->setOnline(!offline);
}

void MainWindow::switchTab(RailTab tab) {
    if (rail_->currentTab() == tab) {
        activateTab(tab);
        return;
    }
    rail_->setCurrentTab(tab);
}

void MainWindow::activateTab(RailTab tab) {
    contentStack_->setCurrentWidget(splitter_);
    switch (tab) {
        case RailTab::Home:
            listStack_->setCurrentWidget(homePane_);
            break;
        case RailTab::Feeds:
            feedsStack_->setCurrentWidget(feedsList_);
            listStack_->setCurrentWidget(feedsStack_);
            feedsList_->reload();
            break;
        case RailTab::Discover:
            listStack_->setCurrentWidget(discoverPage_);
            break;
        case RailTab::Settings:
            listStack_->setCurrentWidget(settingsPage_);
            break;
    }
    if (leftHidden_) toggleLeftPanes();
}

void MainWindow::editFeedPage(const Scope& scope) {
    if (scope.kind == Scope::Kind::Feed && context_.engine != nullptr) {
        auto* dialog = new FeedSettingsDialog(scope.id, context_, this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        connect(dialog, &FeedSettingsDialog::saved, this, &MainWindow::refreshFeedPageTitle);
        dialog->show();
        return;
    }
    if (scope.kind != Scope::Kind::Folder || context_.library == nullptr) return;
    ArticlePage page = feedDetailPane_->page();
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Rename folder"), tr("Name:"),
                                               QLineEdit::Normal, page.title, &ok)
                             .trimmed();
    if (!ok || name.isEmpty()) return;
    context_.library->renameFolder(scope.id, name)
        .then(this, [this, page, name](const services::LibraryResult& result) mutable {
            // Unless the reader has moved on to another page meanwhile.
            const Scope& shown = feedDetailPane_->page().scope;
            if (!result.ok() || shown.kind != page.scope.kind || shown.id != page.scope.id) return;
            page.title = name;
            feedDetailPane_->showPage(page);
        });
}

void MainWindow::refreshFeedPageTitle(qint64 feedId) {
    if (context_.library == nullptr) return;
    context_.library->snapshot().then(this, [this, feedId](const services::LibrarySnapshot& snap) {
        ArticlePage page = feedDetailPane_->page();
        if (page.scope.kind != Scope::Kind::Feed || page.scope.id != feedId) return;
        for (const Feed& feed : snap.feeds) {
            if (feed.id != feedId || feed.displayTitle() == page.title) continue;
            page.title = feed.displayTitle();
            feedDetailPane_->showPage(page);
        }
    });
}

void MainWindow::showAuxView(QWidget* widget) {
    if (widget == nullptr) return;
    if (contentStack_->indexOf(widget) < 0) {
        contentStack_->addWidget(widget);
        orderFocusByLayout(centralWidget());
    }
    contentStack_->setCurrentWidget(widget);
}

void MainWindow::openDeepLink(const QString& urlText) {
    const QUrl url(urlText);
    if (url.scheme() != QLatin1String("tide")) return;
    // A saved search is named as it is, so the name is not read as a path, query or fragment.
    const QLatin1String search("tide://search/");
    if (urlText.startsWith(search)) {
        openSavedSearch(urlText.mid(search.size()));
        return;
    }
    const QString host = url.host();
    const QString path = url.path().mid(1);  // Strip leading '/'.
    bool ok = false;
    const qint64 id = path.toLongLong(&ok);
    if (host == QLatin1String("article") && ok && id > 0) {
        contentStack_->setCurrentWidget(splitter_);
        reader_->showArticle(id);
        raise();
        activateWindow();
    } else if (host == QLatin1String("feed") && ok && id > 0) {
        ArticlePage page;
        page.scope = Scope::feed(id);
        page.canGoBack = true;
        page.canEdit = true;
        feedDetailPane_->showPage(page);
        switchTab(RailTab::Feeds);
        feedsStack_->setCurrentWidget(feedDetailPane_);
        raise();
        activateWindow();
    }
}

void MainWindow::openSavedSearch(const QString& name) {
    raise();
    activateWindow();
    if (context_.engine == nullptr || name.isEmpty()) return;
    context_.engine
        ->submit(storage::StoragePriority::Interactive,
                 [](storage::StorageContext& context) {
                     QVector<storage::SavedSearch> searches;
                     storage::SavedSearchRepository(context.db).list(&searches);
                     return searches;
                 })
        .then(this, [this, name](const QVector<storage::SavedSearch>& searches) {
            const QString decoded = QUrl::fromPercentEncoding(name.toUtf8());
            const storage::SavedSearch* found = nullptr;
            for (const storage::SavedSearch& search : searches) {
                if (search.name == name) {
                    found = &search;
                    break;
                }
                if (search.name == decoded) found = &search;
            }
            if (found == nullptr) return;
            ArticlePage page;
            page.scope = Scope::search(found->query);
            page.title = found->name;
            page.canGoBack = true;
            switchTab(RailTab::Feeds);
            feedDetailPane_->showPage(page);
            feedsStack_->setCurrentWidget(feedDetailPane_);
        });
}

void MainWindow::toggleLeftPanes() {
    if (!leftHidden_ && shown_) QSettings().setValue(kSplitterKey, splitter_->saveState());
    leftHidden_ = !leftHidden_;
    rail_->setVisible(!leftHidden_);
    leftZone_->setVisible(!leftHidden_);
}

void MainWindow::updateDockBadge(int unreadCount) {
    if (context_.dockBadge == nullptr) return;
    const bool enabled =
        context_.settings == nullptr
        || context_.settings->value(QStringLiteral("notifications.dock_badge")).toBool();
    context_.dockBadge->setUnreadCount(enabled ? unreadCount : 0);
}

void MainWindow::setupMenusAndShortcuts() {
    auto addCmd = [&](QMenu* menu, const QString& cmdId, const QString& label,
                      const std::function<void()>& slot) {
        QAction* act = menu->addAction(label);
        act->setObjectName(QStringLiteral("cmd.") + cmdId);
        connect(act, &QAction::triggered, this, slot);
        commandActions_.insert(cmdId, act);
        return act;
    };

    QMenu* fileMenu = menuBar()->addMenu(tr("&File"));
    addCmd(fileMenu, QStringLiteral("add_feed"), tr("Add Feed..."), [this] {
        if (context_.engine != nullptr && context_.feedFinder != nullptr) {
            auto* dlg = new AddFeedDialog(context_, this);
            dlg->setAttribute(Qt::WA_DeleteOnClose);
            connect(dlg, &AddFeedDialog::feedSubscribed, this,
                    [this](qint64) { feedsList_->reload(); });
            dlg->show();
        } else {
            switchTab(RailTab::Discover);
        }
    });
    if (context_.opml != nullptr) {
        opmlIo_ = new OpmlIoController(*context_.opml, context_.theme, this);
        connect(opmlIo_, &OpmlIoController::importFinished, this,
                [this](const services::ImportReport&) { feedsList_->reload(); });
    }
    addCmd(fileMenu, QStringLiteral("import_opml"), tr("Import OPML..."), [this] {
        if (opmlIo_ != nullptr) {
            opmlIo_->promptImport(this);
        } else {
            switchTab(RailTab::Discover);
        }
    });
    if (opmlIo_ != nullptr) {
        QAction* exportAct = fileMenu->addAction(tr("Export OPML..."));
        exportAct->setObjectName(QStringLiteral("cmd.export_opml"));
        connect(exportAct, &QAction::triggered, this, [this] { opmlIo_->promptExport(this); });
    }
    addCmd(fileMenu, QStringLiteral("refresh_current"), tr("Refresh Current Feed"),
           [this] { refreshInView(); });
    addCmd(fileMenu, QStringLiteral("refresh_all"), tr("Refresh All Feeds"), [this] {
        if (context_.scheduler != nullptr) context_.scheduler->refreshAll();
    });
    fileMenu->addSeparator();
    addCmd(fileMenu, QStringLiteral("open_preferences"), tr("Preferences..."),
           [this] { switchTab(RailTab::Settings); });

    QMenu* editMenu = menuBar()->addMenu(tr("&Edit"));
    addCmd(editMenu, QStringLiteral("undo_read"), tr("Undo Mark Read"), [this] {
        if (context_.articleActions != nullptr) context_.articleActions->undo();
    });
    addCmd(editMenu, QStringLiteral("focus_search"), tr("Search Posts"), [this] {
        if (ArticlePane* pane = activeArticlePane()) pane->focusSearch();
    });

    QMenu* articleMenu = menuBar()->addMenu(tr("&Article"));
    addCmd(articleMenu, QStringLiteral("next_article"), tr("Next Post"), [this] {
        if (ArticlePane* pane = activeArticlePane()) pane->selectNext();
    });
    addCmd(articleMenu, QStringLiteral("previous_article"), tr("Previous Post"), [this] {
        if (ArticlePane* pane = activeArticlePane()) pane->selectPrevious();
    });
    articleMenu->addSeparator();
    addCmd(articleMenu, QStringLiteral("mark_read"), tr("Toggle Read"),
           [this] { reader_->toggleRead(); });
    addCmd(articleMenu, QStringLiteral("star"), tr("Toggle Star"),
           [this] { reader_->toggleStar(); });
    addCmd(articleMenu, QStringLiteral("mark_view_read"), tr("Mark All Read"), [this] {
        if (ArticlePane* pane = activeArticlePane()) pane->markAllRead();
    });
    addCmd(articleMenu, QStringLiteral("open_original"), tr("Open Original in Browser"),
           [this] { reader_->openOriginal(); });
    addCmd(articleMenu, QStringLiteral("toggle_extract"), tr("Toggle Extracted Full Text"),
           [this] { reader_->toggleExtracted(); });
    addCmd(articleMenu, QStringLiteral("notes_drawer"), tr("Toggle Notes"),
           [this] { reader_->toggleNotes(); });
    addCmd(articleMenu, QStringLiteral("listen_tts"), tr("Listen / Pause"),
           [this] { reader_->toggleListen(); });
    addCmd(articleMenu, QStringLiteral("tag_picker"), tr("Edit Tags"),
           [this] { reader_->showTagPicker(); });
    addCmd(articleMenu, QStringLiteral("page_down_reader"), tr("Scroll Down"),
           [this] { reader_->pageDown(); });
    addCmd(articleMenu, QStringLiteral("page_up_reader"), tr("Scroll Up"),
           [this] { reader_->pageUp(); });

    QMenu* viewMenu = menuBar()->addMenu(tr("&View"));
    addCmd(viewMenu, QStringLiteral("toggle_sidebar"), tr("Toggle Sidebar & List"),
           [this] { toggleLeftPanes(); });
    addCmd(viewMenu, QStringLiteral("view_all"), tr("Home (All Posts)"), [this] {
        switchTab(RailTab::Home);
        ArticlePage p;
        p.scope = Scope::all();
        homePane_->showPage(p);
    });
    addCmd(viewMenu, QStringLiteral("view_unread"), tr("Unread"), [this] {
        switchTab(RailTab::Home);
        ArticlePage p;
        p.scope = Scope::unread();
        homePane_->showPage(p);
    });
    addCmd(viewMenu, QStringLiteral("view_starred"), tr("Starred"), [this] {
        switchTab(RailTab::Home);
        ArticlePage p;
        p.scope = Scope::starred();
        homePane_->showPage(p);
    });
    addCmd(viewMenu, QStringLiteral("view_today"), tr("Today"), [this] {
        switchTab(RailTab::Home);
        ArticlePage p;
        p.scope = Scope::today();
        homePane_->showPage(p);
    });
    addCmd(viewMenu, QStringLiteral("view_briefing"), tr("Briefing"), [this] {
        if (context_.engine != nullptr) {
            if (briefingView_ == nullptr) {
                briefingView_ = new BriefingView(context_, {}, contentStack_);
                briefingView_->setObjectName(QStringLiteral("mainWindow.briefingView"));
                connect(briefingView_, &BriefingView::articleActivated, this,
                        [this](qint64 articleId) {
                            contentStack_->setCurrentWidget(splitter_);
                            reader_->showArticle(articleId);
                        });
                contentStack_->addWidget(briefingView_);
                orderFocusByLayout(centralWidget());
            }
            // The rail shows where the view belongs, not the page that was open before.
            switchTab(RailTab::Home);
            contentStack_->setCurrentWidget(briefingView_);
            briefingView_->reload();
            if (leftHidden_) toggleLeftPanes();
        } else {
            switchTab(RailTab::Home);
            ArticlePage p;
            p.scope = Scope::digest();
            homePane_->showPage(p);
        }
    });
    addCmd(viewMenu, QStringLiteral("view_dashboard"), tr("Dashboard"), [this] {
        if (context_.engine != nullptr) {
            if (dashboardView_ == nullptr) {
                dashboardView_ = new DashboardView(context_, {}, contentStack_);
                dashboardView_->setObjectName(QStringLiteral("mainWindow.dashboardView"));
                connect(dashboardView_, &DashboardView::articleActivated, this,
                        [this](qint64 articleId) {
                            contentStack_->setCurrentWidget(splitter_);
                            reader_->showArticle(articleId);
                        });
                contentStack_->addWidget(dashboardView_);
                orderFocusByLayout(centralWidget());
            }
            // The rail shows where the view belongs, not the page that was open before.
            switchTab(RailTab::Home);
            contentStack_->setCurrentWidget(dashboardView_);
            dashboardView_->reload();
            if (leftHidden_) toggleLeftPanes();
        } else {
            switchTab(RailTab::Feeds);
        }
    });

    QMenu* toolsMenu = menuBar()->addMenu(tr("&Tools"));
    addCmd(toolsMenu, QStringLiteral("open_rules"), tr("Rules..."),
           [this] { settingsPage_->openRules(); });
    addCmd(toolsMenu, QStringLiteral("browser_extension"), tr("Chrome Extension..."), [this] {
        switchTab(RailTab::Settings);
        settingsPage_->openSection(QStringLiteral("extension"));
    });

    // Fixed secondary aliases (Cmd+F for search, Return for open original).
    auto* findAlias = new QShortcut(QKeySequence::Find, this);
    connect(findAlias, &QShortcut::activated, this, [this] {
        if (ArticlePane* pane = activeArticlePane()) pane->focusSearch();
    });
}

void MainWindow::applyShortcutBindings() {
    for (const core::ShortcutDefault& def : core::SettingsSchema::shortcutDefaults()) {
        QAction* act = commandActions_.value(def.commandId, nullptr);
        if (act == nullptr) continue;
        const QString seq =
            context_.settings != nullptr
                ? context_.settings->value(core::SettingsSchema::shortcutKey(def.commandId))
                      .toString()
                : def.sequence;
        act->setShortcut(seq.isEmpty() ? QKeySequence() : QKeySequence(seq));
    }
}

}  // namespace tide::ui
