#include "platform/linux/linux_bridges.h"

#include <QHash>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>

#include <spdlog/spdlog.h>

#include <memory>

namespace tide::platform::linux_impl {
namespace {

void warnUnavailableOnce() {
    static bool warned = false;
    if (warned) return;
    warned = true;
    spdlog::warn("notify-send is not installed; dropping desktop notifications");
}

QString sanitizeHintValue(QString value) {
    value.remove(QLatin1Char('\r'));
    value.remove(QLatin1Char('\n'));
    return value;
}

class LinuxNotificationBridge final : public INotificationBridge {
public:
    void requestAuthorization() override {
        const bool available = !findNotifySend().isEmpty();
        if (!available) warnUnavailableOnce();
        QTimer::singleShot(0, this, [this, available] { emit authorizationChanged(available); });
    }

    void deliver(const PlatformNotification& n) override {
        const QString program = findNotifySend();
        if (program.isEmpty()) {
            warnUnavailableOnce();
            return;
        }

        QStringList args{QStringLiteral("--app-name=Tide")};
        if (n.quiet) {
            args.append(QStringLiteral("-u"));
            args.append(QStringLiteral("low"));
        }

        QString syncId = sanitizeHintValue(n.identifier);
        if (syncId.isEmpty() && n.feedId > 0) {
            syncId = QStringLiteral("feed-%1").arg(n.feedId);
        }
        if (!syncId.isEmpty()) {
            args.append(QStringLiteral("-h"));
            args.append(QStringLiteral("string:x-canonical-private-synchronous:%1").arg(syncId));
            if (n.feedId > 0) feedReplacementIds_[n.feedId].insert(syncId);
        }

        const QString summary = n.title.isEmpty() ? QStringLiteral("Tide") : n.title;
        QString body;
        if (!n.subtitle.isEmpty() && !n.body.isEmpty()) {
            body = n.subtitle + QLatin1Char('\n') + n.body;
        } else {
            body = !n.subtitle.isEmpty() ? n.subtitle : n.body;
        }

        args.append(QStringLiteral("--"));
        args.append(summary);
        if (!body.isEmpty()) args.append(body);

        // Fire-and-forget so delivery never blocks the UI thread or crashes when D-Bus is absent.
        QProcess process;
        process.setProgram(program);
        process.setArguments(args);
        process.setStandardInputFile(QProcess::nullDevice());
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());
        process.startDetached();
    }

    void removeDeliveredForFeed(qint64 feedId) override {
        if (feedId <= 0) return;
        // notify-send has no close-by-id command without D-Bus; clear tracked replacement IDs.
        feedReplacementIds_.remove(feedId);
    }

private:
    static QString findNotifySend() {
        return QStandardPaths::findExecutable(QStringLiteral("notify-send"));
    }

    QHash<qint64, QSet<QString>> feedReplacementIds_;
};

}  // namespace

std::unique_ptr<INotificationBridge> makeNotificationBridge() {
    return std::make_unique<LinuxNotificationBridge>();
}

}  // namespace tide::platform::linux_impl
