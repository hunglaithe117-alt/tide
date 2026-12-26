// UI workflow helpers for OPML import and atomic OPML export.
#pragma once

#include <QObject>
#include <QString>

#include "services/opml_service.h"

class QWidget;

namespace tide::ui {

class ThemeManager;

// Coordinates File -> Import OPML and File -> Export OPML actions without blocking the UI thread.
// Owns no database handle; delegates all I/O and atomic QSaveFile writes to OpmlService.
class OpmlIoController : public QObject {
    Q_OBJECT

public:
    explicit OpmlIoController(services::OpmlService& opmlService,
                              const ThemeManager* theme = nullptr,
                              QObject* parent = nullptr);

    // Opens a native file dialog and imports / exports the chosen file.
    void promptImport(QWidget* dialogParent = nullptr);
    void promptExport(QWidget* dialogParent = nullptr);

    // Headless-testable entry points that skip QFileDialog.
    void importFromPath(const QString& path, QWidget* reportParent = nullptr,
                        bool showReportDialog = true);
    void exportToPath(const QString& path);

signals:
    void importFinished(const tide::services::ImportReport& report);
    void exportFinished(const tide::services::ExportReport& report, const QString& path);

private:
    services::OpmlService& opmlService_;
    const ThemeManager* theme_ = nullptr;
};

}  // namespace tide::ui
