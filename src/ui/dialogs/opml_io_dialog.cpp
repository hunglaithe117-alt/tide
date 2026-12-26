#include "ui/dialogs/opml_io_dialog.h"

#include <QFileDialog>
#include <QFuture>
#include <QPointer>
#include <QWidget>

#include "ui/dialogs/import_report_dialog.h"

namespace tide::ui {

OpmlIoController::OpmlIoController(services::OpmlService& opmlService, const ThemeManager* theme,
                                   QObject* parent)
    : QObject(parent), opmlService_(opmlService), theme_(theme) {}

void OpmlIoController::promptImport(QWidget* dialogParent) {
    const QString path = QFileDialog::getOpenFileName(
        dialogParent, tr("Import Subscriptions (OPML)"), QString(),
        tr("OPML files (*.opml *.xml);;All files (*)"));
    if (path.isEmpty()) return;
    importFromPath(path, dialogParent, true);
}

void OpmlIoController::promptExport(QWidget* dialogParent) {
    const QString path = QFileDialog::getSaveFileName(
        dialogParent, tr("Export Subscriptions (OPML)"), QStringLiteral("tide-subscriptions.opml"),
        tr("OPML files (*.opml);;XML files (*.xml);;All files (*)"));
    if (path.isEmpty()) return;
    exportToPath(path);
}

void OpmlIoController::importFromPath(const QString& path, QWidget* reportParent,
                                      bool showReportDialog) {
    if (path.isEmpty()) return;
    QPointer<QWidget> parentGuard(reportParent);
    opmlService_.importFile(path).then(
        this, [this, parentGuard, showReportDialog](QFuture<services::ImportReport> future) {
            if (future.resultCount() == 0) return;
            const services::ImportReport report = future.result();
            emit importFinished(report);
            if (!showReportDialog) return;
            auto* dialog = new ImportReportDialog(report, &opmlService_, theme_, parentGuard);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            connect(dialog, &ImportReportDialog::retryCompleted, this,
                    &OpmlIoController::importFinished);
            dialog->show();
        });
}

void OpmlIoController::exportToPath(const QString& path) {
    if (path.isEmpty()) return;
    opmlService_.exportFile(path).then(
        this, [this, path](QFuture<services::ExportReport> future) {
            if (future.resultCount() == 0) return;
            emit exportFinished(future.result(), path);
        });
}

}  // namespace tide::ui
