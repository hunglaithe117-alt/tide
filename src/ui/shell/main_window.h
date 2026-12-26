// Tide main window: 3-zone Feeder-parity shell (IconRail + ListPane stack + ReaderPane),
// native menus, all 24 remappable shortcuts, deep-link routing, and accessibility support.
#pragma once

#include <QHash>
#include <QMainWindow>
#include <QString>

#include "core/types.h"
#include "ui/app_context.h"
#include "ui/shell/icon_rail.h"

class QAction;
class QLabel;
class QSplitter;
class QStackedWidget;

namespace tide::ui {

class ArticlePane;
class BriefingView;
class DashboardView;
class DiscoverPage;
class FeedsListPage;
class OpmlIoController;
class ReaderPane;
class SettingsPage;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(const AppContext& context, QWidget* parent = nullptr);
    ~MainWindow() override;

    void setOffline(bool offline);
    void openDeepLink(const QString& url);
    void switchTab(RailTab tab);

    ArticlePane* activeArticlePane() const;
    ReaderPane* readerPane() const { return reader_; }
    SettingsPage* settingsPage() const { return settingsPage_; }
    IconRail* iconRail() const { return rail_; }

    // Pluggable hooks for additional views (Briefing, Dashboard, custom Sidebar).
    void showAuxView(QWidget* widget);

protected:
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    void setupMenusAndShortcuts();
    void applyShortcutBindings();
    void toggleLeftPanes();
    void updateDockBadge(int unreadCount);
    void refreshFeedPageTitle(qint64 feedId);
    void editFeedPage(const Scope& scope);
    void refreshInView();
    void openSavedSearch(const QString& name);
    // The window's frame and the list's width, kept across launches.
    void restoreWindowState();
    void saveWindowState();

    // Connects both initial tab switching and returning from full-width aux views.
    void activateTab(RailTab tab);

    AppContext context_;
    QLabel* offlineBanner_ = nullptr;
    IconRail* rail_ = nullptr;
    QSplitter* splitter_ = nullptr;
    QWidget* leftZone_ = nullptr;
    QStackedWidget* contentStack_ = nullptr;
    QStackedWidget* listStack_ = nullptr;

    ArticlePane* homePane_ = nullptr;
    QStackedWidget* feedsStack_ = nullptr;
    FeedsListPage* feedsList_ = nullptr;
    ArticlePane* feedDetailPane_ = nullptr;
    DiscoverPage* discoverPage_ = nullptr;
    SettingsPage* settingsPage_ = nullptr;
    BriefingView* briefingView_ = nullptr;
    DashboardView* dashboardView_ = nullptr;
    OpmlIoController* opmlIo_ = nullptr;
    ReaderPane* reader_ = nullptr;

    QHash<QString, QAction*> commandActions_;
    bool leftHidden_ = false;
    bool shown_ = false;  // Only a window the user has seen has a place worth keeping.
};

}  // namespace tide::ui
