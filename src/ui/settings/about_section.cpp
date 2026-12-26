#include "ui/settings/about_section.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QPlainTextEdit>
#include <QPushButton>

#include "ui/dialogs/licenses_dialog.h"

namespace tide::ui {
namespace {

QString thirdPartyNotices() {
    QString text = QStringLiteral(
        "Tide RSS Reader\n"
        "Copyright (c) 2026 Tide contributors. MIT License.\n\n"
        "Third-Party Libraries:\n"
        "- Qt 6 (LGPLv3 / GPLv3) — https://www.qt.io/\n"
        "  Qt 6 is dynamically linked as separate shared frameworks inside the\n"
        "  application bundle under LGPLv3 Section 4(d). Users may replace or\n"
        "  relink the Qt 6 dynamic libraries with compatible modified versions.\n"
        "- SQLite (Public Domain) — https://www.sqlite.org/\n"
        "- libxml2 (MIT License) — https://gitlab.gnome.org/GNOME/libxml2\n"
        "- lexbor (Apache 2.0 License) — https://lexbor.com/\n"
        "- spdlog (MIT License) — https://github.com/gabime/spdlog\n"
        "- fmt (MIT License) — https://fmt.dev/\n"
        "- Catch2 (BSL-1.0, test builds only) — https://github.com/catchorg/Catch2\n"
        "- The libraries Qt is linked with (OpenSSL, ICU, GLib, FreeType, HarfBuzz and\n"
        "  others). Their licence texts are under Licenses.\n"
        "Portions of this software are copyright (c) The FreeType Project.\n");
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        QDir(appDir).filePath(QStringLiteral("../Resources/licenses/lgpl-3.0.txt")),
        QDir(appDir).filePath(QStringLiteral("../share/tide/licenses/lgpl-3.0.txt")),
        QDir(appDir).filePath(QStringLiteral("licenses/lgpl-3.0.txt")),
    };
    for (const QString& lgplPath : candidates) {
        QFile lgplFile(lgplPath);
        if (lgplFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            text += QStringLiteral("\n--- LGPLv3 (full text: lgpl-3.0.txt) ---\n\n")
                    + QString::fromUtf8(lgplFile.readAll()).trimmed() + QLatin1Char('\n');
            break;
        }
    }
    return text;
}

}  // namespace

AboutSection::AboutSection(const ThemeManager* theme, QWidget* parent)
    : SettingsColumn(tr("About Tide"), tr("Settings"), theme, parent) {
    SettingsGroup* info = addGroup(tr("Application"));
    const QString version = QCoreApplication::applicationVersion().isEmpty()
                                ? QStringLiteral("0.1.0")
                                : QCoreApplication::applicationVersion();
    info->addRow(tr("Version"), {}, mutedLabel(version));
    info->addRow(tr("Qt"), {}, mutedLabel(QString::fromLatin1(qVersion())));

    SettingsGroup* licenses = addGroup(tr("Third-Party Licenses"));
    auto* viewer = new QPlainTextEdit;
    viewer->setReadOnly(true);
    viewer->setPlainText(thirdPartyNotices());
    viewer->setMinimumHeight(200);
    viewer->setObjectName(QStringLiteral("about.licenses"));
    viewer->setAccessibleName(tr("Third-Party Licenses"));
    licenses->addRow(viewer);

    auto* fullBtn = new QPushButton(tr("View Full Licenses..."));
    fullBtn->setObjectName(QStringLiteral("about.fullLicensesButton"));
    connect(fullBtn, &QPushButton::clicked, this, [this, theme] {
        auto* dlg = new LicensesDialog(theme, this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->show();
    });
    licenses->addRow(tr("Full license texts"), {}, fullBtn);
}

}  // namespace tide::ui
