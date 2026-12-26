// Briefing ("Today" Digest) view (T6.6a): non-hidden articles in a selectable time window
// (Today / 24h / 7d), grouped by Folder->Feed or Tag, starred/tagged first, persistent group
// collapse state, keyboard navigation, and undoable "Mark group read".
#pragma once

#include <QHash>
#include <QSet>
#include <QString>
#include <QVector>
#include <QWidget>

#include <memory>

#include "services/briefing_service.h"
#include "ui/app_context.h"

class QComboBox;
class QLabel;
class QPushButton;
class QScrollArea;
class QStackedWidget;
class QVBoxLayout;

namespace tide::ui {

class StateView;
class TabStrip;

class BriefingView : public QWidget {
    Q_OBJECT

public:
    explicit BriefingView(const AppContext& context, services::BriefingService::Clock clock = {},
                          QWidget* parent = nullptr);
    ~BriefingView() override;

    services::BriefingWindow window() const { return window_; }
    void setWindow(services::BriefingWindow window);

    services::BriefingGrouping grouping() const { return grouping_; }
    void setGrouping(services::BriefingGrouping grouping);

    // Optional QSettings key prefix (useful to isolate state in tests).
    void setStatePrefix(const QString& prefix);

    bool isGroupCollapsed(const QString& groupKey) const;
    void setGroupCollapsed(const QString& groupKey, bool collapsed);

    const services::Briefing& currentBriefing() const { return briefing_; }
    int visibleArticleRowCount() const { return static_cast<int>(articleButtons_.size()); }
    int focusedArticleIndex() const { return focusedRow_; }

public slots:
    void reload();
    void markGroupRead(const QString& groupKey);

signals:
    void articleActivated(qint64 articleId);
    void briefingLoaded(const tide::services::Briefing& briefing);
    void markGroupReadRequested(const QVector<qint64>& articleIds);

protected:
    void keyPressEvent(QKeyEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void renderBriefing();
    void loadCollapsedState();
    void saveCollapsedState(const QString& groupKey, bool collapsed);
    bool isRowNavigable(int index) const;
    int nextNavigableRow(int from, int step) const;
    bool handleNavigationKey(QKeyEvent* event);
    void focusArticleRow(int index);
    void applyTheme();

    AppContext context_;
    services::BriefingService* service_ = nullptr;
    std::unique_ptr<services::BriefingService> ownedService_;
    services::BriefingWindow window_ = services::BriefingWindow::Today;
    services::BriefingGrouping grouping_ = services::BriefingGrouping::FolderAndFeed;
    services::Briefing briefing_;
    QString statePrefix_ = QStringLiteral("briefing/collapsed");
    QSet<QString> collapsedGroups_;
    QHash<QString, QVector<qint64>> groupArticleIds_;
    QHash<QString, QWidget*> groupBodies_;
    QHash<QString, QPushButton*> groupToggles_;
    QVector<QPushButton*> articleButtons_;
    QVector<qint64> articleButtonIds_;
    QVector<QString> articleButtonGroupKeys_;
    int focusedRow_ = -1;
    quint64 loadGeneration_ = 0;

    QLabel* titleLabel_ = nullptr;
    QLabel* summaryLabel_ = nullptr;
    TabStrip* windowTabs_ = nullptr;
    QComboBox* groupingCombo_ = nullptr;
    QPushButton* refreshButton_ = nullptr;

    QStackedWidget* stack_ = nullptr;
    StateView* stateView_ = nullptr;
    QScrollArea* scrollArea_ = nullptr;
    QWidget* contentHost_ = nullptr;
    QVBoxLayout* contentLayout_ = nullptr;
};

}  // namespace tide::ui
