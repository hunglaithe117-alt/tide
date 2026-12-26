#include "ui/dialogs/import_report_dialog.h"

#include <QFuture>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#include "ui/theme.h"
#include "ui/widgets/accessibility.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {

ImportReportDialog::ImportReportDialog(const services::ImportReport& report,
                                       services::OpmlService* opmlService,
                                       const ThemeManager* theme, QWidget* parent)
    : QDialog(parent), report_(report), opmlService_(opmlService), theme_(theme) {
    setWindowTitle(tr("OPML Import Report"));
    setMinimumSize(580, 420);

    auto* layout = new QVBoxLayout(this);
    layout->setSpacing(10);

    summaryLabel_ = new QLabel(this);
    summaryLabel_->setObjectName(QStringLiteral("opml.summary"));
    summaryLabel_->setWordWrap(true);
    layout->addWidget(summaryLabel_);

    errorBanner_ = new QLabel(this);
    errorBanner_->setObjectName(QStringLiteral("opml.error"));
    errorBanner_->setWordWrap(true);
    errorBanner_->hide();
    layout->addWidget(errorBanner_);

    duplicatesHeader_ = new QLabel(this);
    layout->addWidget(duplicatesHeader_);

    duplicatesList_ = new QListWidget(this);
    duplicatesList_->setObjectName(QStringLiteral("opml.duplicates"));
    duplicatesList_->setAccessibleName(tr("Skipped duplicates"));
    duplicatesList_->setMaximumHeight(120);
    layout->addWidget(duplicatesList_);

    failedHeader_ = new QLabel(this);
    layout->addWidget(failedHeader_);

    failedTable_ = new QTableWidget(0, 3, this);
    failedTable_->setObjectName(QStringLiteral("opml.failed"));
    failedTable_->setAccessibleName(tr("Feeds that failed"));
    failedTable_->setHorizontalHeaderLabels({tr("Title"), tr("URL (editable)"), tr("Reason")});
    failedTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    failedTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    failedTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    failedTable_->verticalHeader()->setVisible(false);
    failedTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(failedTable_, 1);

    auto* buttons = new QHBoxLayout;
    retryButton_ = new QPushButton(tr("Retry Failed"), this);
    retryButton_->setObjectName(QStringLiteral("opml.retry"));
    connect(retryButton_, &QPushButton::clicked, this, &ImportReportDialog::retryFailed);
    buttons->addWidget(retryButton_);
    buttons->addStretch();

    closeButton_ = new QPushButton(tr("Close"), this);
    closeButton_->setDefault(true);
    connect(closeButton_, &QPushButton::clicked, this, &QDialog::accept);
    buttons->addWidget(closeButton_);
    layout->addLayout(buttons);

    if (theme_ != nullptr) {
        connect(theme_, &ThemeManager::changed, this, &ImportReportDialog::applyTheme);
    }
    applyTheme();
    refreshUi();
    orderFocusByLayout(this);
}

void ImportReportDialog::setReport(const services::ImportReport& report) {
    report_ = report;
    refreshUi();
}

QVector<services::OpmlFailure> ImportReportDialog::editedFailedItems() const {
    QVector<services::OpmlFailure> items = report_.failedItems;
    const int rows = std::min(static_cast<int>(items.size()), failedTable_->rowCount());
    for (int row = 0; row < rows; ++row) {
        if (const QTableWidgetItem* urlItem = failedTable_->item(row, 1)) {
            items[row].url = urlItem->text().trimmed();
        }
    }
    return items;
}

void ImportReportDialog::setFailedItemUrl(int row, const QString& newUrl) {
    if (row < 0 || row >= failedTable_->rowCount()) return;
    if (QTableWidgetItem* urlItem = failedTable_->item(row, 1)) {
        urlItem->setText(newUrl);
    }
}

void ImportReportDialog::retryFailed() {
    const QVector<services::OpmlFailure> items = editedFailedItems();
    if (items.isEmpty()) return;

    emit retryRequested(items);
    if (opmlService_ == nullptr) return;

    retryButton_->setEnabled(false);
    retryButton_->setText(tr("Retrying…"));

    opmlService_->retryFailed(items).then(this, [this](QFuture<services::ImportReport> future) {
        retryButton_->setText(tr("Retry Failed"));
        if (future.resultCount() == 0) {
            retryButton_->setEnabled(!report_.failedItems.isEmpty());
            return;
        }
        const services::ImportReport next = future.result();
        if (!next.ok()) {
            errorBanner_->setText(next.error);
            errorBanner_->show();
            retryButton_->setEnabled(!report_.failedItems.isEmpty());
            return;
        }
        report_.importedCount += next.importedCount;
        report_.skippedDuplicateCount += next.skippedDuplicateCount;
        report_.createdFolderCount += next.createdFolderCount;
        report_.assignedFolderCount += next.assignedFolderCount;
        report_.skippedDuplicates.append(next.skippedDuplicates);
        report_.failedItems = next.failedItems;
        report_.error.clear();
        refreshUi();
        emit retryCompleted(report_);
    });
}

void ImportReportDialog::refreshUi() {
    if (!report_.ok()) {
        errorBanner_->setText(report_.error);
        errorBanner_->show();
        summaryLabel_->setText(tr("Import could not be completed."));
    } else {
        errorBanner_->hide();
        summaryLabel_->setText(
            tr("Imported %1 feed(s), created %2 folder(s), skipped %3 duplicate(s), %4 failed.")
                .arg(report_.importedCount)
                .arg(report_.createdFolderCount)
                .arg(report_.skippedDuplicateCount)
                .arg(static_cast<int>(report_.failedItems.size())));
    }

    duplicatesList_->clear();
    const bool hasDuplicates = !report_.skippedDuplicates.isEmpty();
    duplicatesHeader_->setVisible(hasDuplicates);
    duplicatesList_->setVisible(hasDuplicates);
    if (hasDuplicates) {
        duplicatesHeader_->setText(
            tr("Skipped duplicates (%1):").arg(static_cast<int>(report_.skippedDuplicates.size())));
        for (const services::OpmlDuplicate& dup : std::as_const(report_.skippedDuplicates)) {
            const QString label = dup.title.isEmpty()
                                      ? dup.url
                                      : QStringLiteral("%1 — %2").arg(dup.title, dup.url);
            duplicatesList_->addItem(label);
        }
    }

    const int failedCount = static_cast<int>(report_.failedItems.size());
    failedHeader_->setVisible(failedCount > 0);
    failedTable_->setVisible(failedCount > 0);
    failedTable_->setRowCount(failedCount);
    if (failedCount > 0) {
        failedHeader_->setText(
            tr("Failed items (%1) — edit any URL below and click Retry Failed:")
                .arg(failedCount));
        for (int row = 0; row < failedCount; ++row) {
            const services::OpmlFailure& item = report_.failedItems.at(row);
            auto* titleCell = new QTableWidgetItem(item.title);
            titleCell->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            auto* urlCell = new QTableWidgetItem(item.url);
            urlCell->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsEditable);
            auto* reasonCell = new QTableWidgetItem(item.reason);
            reasonCell->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            failedTable_->setItem(row, 0, titleCell);
            failedTable_->setItem(row, 1, urlCell);
            failedTable_->setItem(row, 2, reasonCell);
        }
    }

    retryButton_->setEnabled(failedCount > 0);
}

void ImportReportDialog::applyTheme() {
    const Theme& theme = themeOf(theme_);
    errorBanner_->setStyleSheet(
        QStringLiteral("QLabel { color: %1; padding: 6px 8px; border: 1px solid %1; "
                       "border-radius: 4px; }")
            .arg(theme.danger.name()));
}

}  // namespace tide::ui
