#include "ui/dialogs/licenses_dialog.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtGlobal>

#include "ui/theme.h"
#include "ui/widgets/accessibility.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {

QString loadBundledLicenseText(const QString& filename) {
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        QDir(appDir).filePath(QStringLiteral("../Resources/licenses/") + filename),
        QDir(appDir).filePath(QStringLiteral("../share/tide/licenses/") + filename),
        QDir(appDir).filePath(QStringLiteral("licenses/") + filename),
    };
    for (const QString& path : candidates) {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            return QString::fromUtf8(file.readAll()).trimmed();
        }
    }
    return {};
}

QString buildLicenseDocument(const QString& tideVersion, const QString& qtRuntimeVersion) {
    QString doc =
        QStringLiteral(
            "Tide RSS Reader %1\n"
            "Qt Runtime Version: %2 (compiled against Qt %3)\n"
            "\n"
            "========================================================================\n"
            "Qt 6 — GNU Lesser General Public License v3.0 (LGPLv3)\n"
            "========================================================================\n"
            "Tide dynamically links against the Qt 6 framework (QtCore, QtGui,\n"
            "QtWidgets, QtNetwork, QtConcurrent) under the terms of the GNU Lesser\n"
            "General Public License, version 3 (LGPLv3).\n"
            "\n"
            "Dynamic-Linking & Relinking Notice:\n"
            "In accordance with Section 4(d) of the LGPLv3, Qt 6 is dynamically\n"
            "linked as separate shared frameworks/libraries inside the application\n"
            "bundle. Users are entitled to replace or relink the Qt 6 dynamic\n"
            "libraries with compatible modified versions, and to reverse-engineer\n"
            "solely for debugging such modifications. The complete text of the\n"
            "LGPLv3 and Qt source code are available from https://www.qt.io/ and\n"
            "https://www.gnu.org/licenses/lgpl-3.0.html.\n"
            "\n"
            "========================================================================\n"
            "SQLite — Public Domain\n"
            "========================================================================\n"
            "SQLite (including FTS5) has been dedicated to the public domain by its\n"
            "authors (https://www.sqlite.org/copyright.html).\n"
            "\n"
            "========================================================================\n"
            "libxml2 — MIT License\n"
            "========================================================================\n"
            "Copyright (C) 1998-2024 Daniel Veillard and contributors.\n"
            "Permission is hereby granted, free of charge, to any person obtaining a\n"
            "copy of this software and associated documentation files (the\n"
            "\"Software\"), to deal in the Software without restriction, including\n"
            "without limitation the rights to use, copy, modify, merge, publish,\n"
            "distribute, sublicense, and/or sell copies of the Software, subject to\n"
            "the MIT License notice.\n"
            "\n"
            "========================================================================\n"
            "lexbor — Apache License, Version 2.0\n"
            "========================================================================\n"
            "Copyright (C) Alexander Borisov and contributors.\n"
            "Licensed under the Apache License, Version 2.0 (the \"License\"); you\n"
            "may not use this software except in compliance with the License.\n"
            "A copy of the License is available at\n"
            "https://www.apache.org/licenses/LICENSE-2.0.\n"
            "\n"
            "========================================================================\n"
            "spdlog — MIT License\n"
            "========================================================================\n"
            "Copyright (c) 2016 Gabi Melman.\n"
            "Distributed under the MIT License.\n"
            "\n"
            "========================================================================\n"
            "Catch2 (Test Suite) — Boost Software License 1.0 (BSL-1.0)\n"
            "========================================================================\n"
            "Distributed under the Boost Software License, Version 1.0.\n"
            "See https://www.boost.org/LICENSE_1_0.txt.\n")
            .arg(tideVersion, qtRuntimeVersion, QStringLiteral(QT_VERSION_STR));
    struct BundledFile {
        const char* heading;
        const char* filename;
    };
    const BundledFile kBundledFiles[] = {
        {"GNU Lesser General Public License v3.0 (lgpl-3.0.txt)", "lgpl-3.0.txt"},
        {"GNU General Public License v3.0 (gpl-3.0.txt)", "gpl-3.0.txt"},
        {"libxml2 (libxml2.txt)", "libxml2.txt"},
        {"lexbor (lexbor.txt)", "lexbor.txt"},
        {"spdlog (spdlog.txt)", "spdlog.txt"},
        {"fmt (fmt.txt)", "fmt.txt"},
    };
    const auto append = [&doc](const QString& heading, const QString& filename) {
        const QString fullText = loadBundledLicenseText(filename);
        if (fullText.isEmpty()) return;
        doc += QStringLiteral(
                   "\n========================================================================\n"
                   "Full Text — %1\n"
                   "========================================================================\n\n")
                   .arg(heading)
               + fullText + QLatin1Char('\n');
    };
    QStringList named;
    for (const BundledFile& entry : kBundledFiles) {
        named.append(QString::fromLatin1(entry.filename));
        append(QString::fromLatin1(entry.heading), named.last());
    }
    // The libraries the bundled Qt is linked with: whatever else was copied into the folder.
    const QDir folder(QCoreApplication::applicationDirPath()
                      + QStringLiteral("/../Resources/licenses"));
    for (const QString& filename :
         folder.entryList({QStringLiteral("*.txt")}, QDir::Files, QDir::Name)) {
        if (!named.contains(filename)) append(filename, filename);
    }
    return doc;
}

}  // namespace

LicensesDialog::LicensesDialog(const ThemeManager* theme, QWidget* parent)
    : QDialog(parent), theme_(theme) {
    setWindowTitle(tr("Third-Party Licenses"));
    setMinimumSize(600, 480);

    const QString appVersion = QCoreApplication::applicationVersion().isEmpty()
                                   ? QStringLiteral("0.1.0")
                                   : QCoreApplication::applicationVersion();
    const QString qtVersion = QString::fromLatin1(qVersion());

    auto* layout = new QVBoxLayout(this);
    layout->setSpacing(10);

    headerLabel_ = new QLabel(tr("Tide — Open-Source & Third-Party Notices"), this);
    headerLabel_->setObjectName(QStringLiteral("licenses.header"));
    QFont headerFont = headerLabel_->font();
    headerFont.setPointSize(headerFont.pointSize() + 2);
    headerFont.setBold(true);
    headerLabel_->setFont(headerFont);
    layout->addWidget(headerLabel_);

    versionLabel_ = new QLabel(
        tr("Tide %1 · Qt %2 (LGPLv3 dynamic linking)").arg(appVersion, qtVersion), this);
    versionLabel_->setObjectName(QStringLiteral("licenses.version"));
    versionLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(versionLabel_);

    textView_ = new QPlainTextEdit(this);
    textView_->setObjectName(QStringLiteral("licenses.text"));
    textView_->setAccessibleName(tr("License notices"));
    textView_->setReadOnly(true);
    textView_->setPlainText(buildLicenseDocument(appVersion, qtVersion));
    layout->addWidget(textView_, 1);

    auto* buttons = new QHBoxLayout;
    copyButton_ = new QPushButton(tr("Copy Notices"), this);
    connect(copyButton_, &QPushButton::clicked, this, [this] {
        if (QClipboard* clipboard = QGuiApplication::clipboard()) {
            clipboard->setText(textView_->toPlainText());
        }
    });
    closeButton_ = new QPushButton(tr("Close"), this);
    closeButton_->setDefault(true);
    connect(closeButton_, &QPushButton::clicked, this, &QDialog::accept);
    buttons->addWidget(copyButton_);
    buttons->addStretch();
    buttons->addWidget(closeButton_);
    layout->addLayout(buttons);

    if (theme_ != nullptr) {
        connect(theme_, &ThemeManager::changed, this, &LicensesDialog::applyTheme);
    }
    applyTheme();
    orderFocusByLayout(this);
}

QString LicensesDialog::versionSummary() const {
    return versionLabel_->text();
}

QString LicensesDialog::licenseText() const {
    return textView_->toPlainText();
}

void LicensesDialog::applyTheme() {
    const Theme& theme = themeOf(theme_);
    versionLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(theme.muted.name()));
}

}  // namespace tide::ui
