// Saves pictures of widgets for a person to look at. Off unless TIDE_SHOT_DIR names a directory.
#pragma once

#include <QDir>
#include <QPixmap>
#include <QString>
#include <QWidget>

namespace tide::test {

inline void saveShot(QWidget& widget, const QString& name) {
    const QString directory = qEnvironmentVariable("TIDE_SHOT_DIR");
    if (directory.isEmpty()) return;
    QDir().mkpath(directory);
    widget.grab().save(QDir(directory).filePath(name + QStringLiteral(".png")));
}

}  // namespace tide::test
