// Displays the result of an OPML import and lets the user edit and retry failed items.
#pragma once

#include <QDialog>
#include <QVector>

#include "services/opml_service.h"

class QLabel;
class QListWidget;
class QPushButton;
class QTableWidget;

namespace tide::ui {

class ThemeManager;

class ImportReportDialog : public QDialog {
    Q_OBJECT

public:
    // `opmlService` and `theme` may be null. When `opmlService` is provided, clicking
    // "Retry Failed" runs OpmlService::retryFailed() asynchronously and updates this dialog
    // in place. Otherwise `retryRequested` is emitted for the caller to handle.
    explicit ImportReportDialog(const services::ImportReport& report,
                                services::OpmlService* opmlService = nullptr,
                                const ThemeManager* theme = nullptr,
                                QWidget* parent = nullptr);

    const services::ImportReport& report() const { return report_; }

    // Replaces the displayed report (e.g. after an external retry).
    void setReport(const services::ImportReport& report);

    // Reads any URL edits the user made in the failed-items table.
    QVector<services::OpmlFailure> editedFailedItems() const;

    // Programmatic helper for tests and callers.
    void setFailedItemUrl(int row, const QString& newUrl);

public slots:
    void retryFailed();

signals:
    void retryRequested(const QVector<tide::services::OpmlFailure>& items);
    void retryCompleted(const tide::services::ImportReport& combinedReport);

private:
    void refreshUi();
    void applyTheme();

    services::ImportReport report_;
    services::OpmlService* opmlService_ = nullptr;
    const ThemeManager* theme_ = nullptr;

    QLabel* summaryLabel_ = nullptr;
    QLabel* errorBanner_ = nullptr;
    QLabel* duplicatesHeader_ = nullptr;
    QListWidget* duplicatesList_ = nullptr;
    QLabel* failedHeader_ = nullptr;
    QTableWidget* failedTable_ = nullptr;
    QPushButton* retryButton_ = nullptr;
    QPushButton* closeButton_ = nullptr;
};

}  // namespace tide::ui
