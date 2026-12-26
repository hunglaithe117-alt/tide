#include "platform/linux/linux_bridges.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <spdlog/spdlog.h>

#include <memory>

namespace tide::platform::linux_impl {
namespace {

constexpr const char* kDesktopFileName = "app.tide.reader.desktop";

void setError(QString* error, const QString& message) {
    if (error != nullptr) *error = message;
}

QString autostartFilePath() {
    // Per XDG Base Directory Specification, ignore empty or relative XDG_CONFIG_HOME.
    QString configHome = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (configHome.isEmpty() || !QFileInfo(configHome).isAbsolute()) {
        const QString home = QDir::homePath();
        if (home.isEmpty()) return {};
        configHome = QDir(home).filePath(QStringLiteral(".config"));
    }
    return QDir(configHome)
        .filePath(QStringLiteral("autostart/%1").arg(QString::fromLatin1(kDesktopFileName)));
}

// Formats a single executable path argument per the freedesktop Desktop Entry Specification.
QString quoteExecArg(const QString& path) {
    QString escaped;
    escaped.reserve(path.size() + 8);
    escaped.append(QLatin1Char('"'));
    for (const QChar c : path) {
        if (c == QLatin1Char('%')) {
            escaped.append(QStringLiteral("%%"));
        } else if (c == QLatin1Char('\\')) {
            // One escape layer for Exec quoting, a second for desktop string value unescaping.
            escaped.append(QStringLiteral("\\\\\\\\"));
        } else if (c == QLatin1Char('"') || c == QLatin1Char('`') || c == QLatin1Char('$')) {
            escaped.append(QStringLiteral("\\\\"));
            escaped.append(c);
        } else {
            escaped.append(c);
        }
    }
    escaped.append(QLatin1Char('"'));
    return escaped;
}

bool desktopEntryIsDisabled(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return false;
    while (!file.atEnd()) {
        const QByteArray line = file.readLine().trimmed();
        if (line == "Hidden=true" || line == "X-GNOME-Autostart-enabled=false") return true;
    }
    return false;
}

class LinuxLoginItemBridge final : public ILoginItemBridge {
public:
    LoginItemStatus status() const override {
        if (QCoreApplication::applicationFilePath().isEmpty()) {
            return LoginItemStatus::Unavailable;
        }
        const QString path = autostartFilePath();
        if (path.isEmpty() || !QFileInfo::exists(path)) return LoginItemStatus::Disabled;
        return desktopEntryIsDisabled(path) ? LoginItemStatus::Disabled : LoginItemStatus::Enabled;
    }

    bool isLaunchAtLoginEnabled() const override { return status() == LoginItemStatus::Enabled; }

    bool setLaunchAtLoginEnabled(bool enabled, QString* error) override {
        setError(error, {});
        const QString execPath = QCoreApplication::applicationFilePath();
        if (execPath.isEmpty()) {
            setError(error,
                     QStringLiteral("Launch at login is unavailable: executable path is empty."));
            return false;
        }
        const QString path = autostartFilePath();
        if (path.isEmpty()) {
            setError(error,
                     QStringLiteral("Launch at login is unavailable: config directory not found."));
            return false;
        }

        if (!enabled) {
            if (!QFileInfo::exists(path)) return true;
            if (!QFile::remove(path)) {
                const QString message =
                    QStringLiteral("Failed to remove autostart file: %1").arg(path);
                spdlog::warn("login item: {}", message.toStdString());
                setError(error, message);
                return false;
            }
            return true;
        }

        const QString dirPath = QFileInfo(path).path();
        if (!QDir().mkpath(dirPath)) {
            const QString message =
                QStringLiteral("Failed to create autostart directory: %1").arg(dirPath);
            spdlog::warn("login item: {}", message.toStdString());
            setError(error, message);
            return false;
        }

        const QString contents = QStringLiteral(
                                     "[Desktop Entry]\n"
                                     "Type=Application\n"
                                     "Version=1.0\n"
                                     "Name=Tide\n"
                                     "Comment=RSS and Atom feed reader\n"
                                     "Exec=%1\n"
                                     "Terminal=false\n"
                                     "Categories=Network;News;Feed;\n"
                                     "X-GNOME-Autostart-enabled=true\n")
                                     .arg(quoteExecArg(execPath));

        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            const QString message = QStringLiteral("Failed to open autostart file: %1")
                                        .arg(file.errorString());
            spdlog::warn("login item: {}", message.toStdString());
            setError(error, message);
            return false;
        }
        const QByteArray bytes = contents.toUtf8();
        if (file.write(bytes) != bytes.size() || !file.commit()) {
            const QString message = QStringLiteral("Failed to write autostart file: %1")
                                        .arg(file.errorString());
            spdlog::warn("login item: {}", message.toStdString());
            setError(error, message);
            return false;
        }
        return true;
    }
};

}  // namespace

std::unique_ptr<ILoginItemBridge> makeLoginItemBridge() {
    return std::make_unique<LinuxLoginItemBridge>();
}

}  // namespace tide::platform::linux_impl
