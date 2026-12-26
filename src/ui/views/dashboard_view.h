// Local Dashboard view (T6.6a): responsive 2-3 column grid of unlimited cards (feed, folder,
// tag, saved search, smart view), 1-3 column spans, drag-reorder persistence, and clean
// degradation when a card's source has been deleted.
#pragma once

#include <QFrame>
#include <QHash>
#include <QPoint>
#include <QString>
#include <QVector>
#include <QWidget>

#include <memory>

#include "services/dashboard_service.h"
#include "ui/app_context.h"

class QGridLayout;
class QLabel;
class QPushButton;
class QScrollArea;
class QStackedWidget;

namespace tide::ui {

class StateView;
class ThemeManager;

// One card inside DashboardView. Supports drag-and-drop reordering by widget ID.
class DashboardCardWidget : public QFrame {
    Q_OBJECT

public:
    static constexpr const char* kDragMimeType = "application/x-tide-dashboard-widget-id";

    DashboardCardWidget(const services::DashboardCard& card, const ThemeManager* theme,
                        QWidget* parent = nullptr);

    qint64 widgetId() const { return card_.widget.id; }
    const services::DashboardCard& card() const { return card_; }
    QString missingSourceText() const;

signals:
    void articleActivated(qint64 articleId);
    void refreshRequested(qint64 widgetId);
    void markReadRequested(qint64 widgetId);
    void editRequested(qint64 widgetId);
    void removeRequested(qint64 widgetId);
    void reorderDropped(qint64 draggedWidgetId, qint64 targetWidgetId);

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    services::DashboardCard card_;
    const ThemeManager* theme_ = nullptr;
    QPoint dragStartPos_;
    QLabel* missingLabel_ = nullptr;
};

class DashboardView : public QWidget {
    Q_OBJECT

public:
    explicit DashboardView(const AppContext& context, services::DashboardService::Clock clock = {},
                           QWidget* parent = nullptr);
    ~DashboardView() override;

    const services::DashboardSnapshot& currentSnapshot() const { return snapshot_; }
    int cardCount() const { return static_cast<int>(snapshot_.cards.size()); }
    int gridColumnCount() const { return gridColumns_; }
    int placedColumnSpan(qint64 widgetId) const { return placedSpans_.value(widgetId, 0); }
    DashboardCardWidget* cardWidget(qint64 widgetId) const { return cardWidgets_.value(widgetId); }

public slots:
    void reload();
    void openAddCardDialog();
    void openEditCardDialog(qint64 widgetId);
    void addCard(const services::DashboardSource& source, const QString& title, int columnSpan,
                 int maxItems);
    void removeCard(qint64 widgetId);
    void reorderCards(const QVector<qint64>& widgetIds);
    void markCardRead(qint64 widgetId);
    void refreshCard(qint64 widgetId);
    void refreshAll();

signals:
    void articleActivated(qint64 articleId);
    void snapshotLoaded(const tide::services::DashboardSnapshot& snapshot);
    void refreshFeedsRequested(const QVector<qint64>& feedIds);
    void markCardReadRequested(const QVector<qint64>& articleIds);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    int columnsForWidth(int width) const;
    void rebuildGrid();
    void handleReorderDrop(qint64 draggedId, qint64 targetId);
    const services::DashboardCard* findCard(qint64 widgetId) const;
    void applyTheme();

    AppContext context_;
    services::DashboardService* service_ = nullptr;
    std::unique_ptr<services::DashboardService> ownedService_;
    services::DashboardSnapshot snapshot_;
    QHash<qint64, DashboardCardWidget*> cardWidgets_;
    QHash<qint64, int> placedSpans_;
    int gridColumns_ = 3;
    int lastStretchRow_ = -1;
    quint64 loadGeneration_ = 0;

    QLabel* titleLabel_ = nullptr;
    QLabel* errorBanner_ = nullptr;
    QPushButton* addButton_ = nullptr;
    QPushButton* refreshAllButton_ = nullptr;

    QStackedWidget* stack_ = nullptr;
    StateView* stateView_ = nullptr;
    QScrollArea* scrollArea_ = nullptr;
    QWidget* gridHost_ = nullptr;
    QGridLayout* gridLayout_ = nullptr;
};

}  // namespace tide::ui
