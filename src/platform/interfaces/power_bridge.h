// 06 §2 — sleep, screen lock and user idle time. Drives FetchScheduler pausing (03).
#pragma once

#include <QObject>

namespace tide::platform {

class IPowerAndActivityBridge : public QObject {
    Q_OBJECT

public:
    ~IPowerAndActivityBridge() override = default;

    virtual bool isSystemSleeping() const = 0;
    virtual bool isScreenLocked() const = 0;
    virtual qint64 userIdleSeconds() const = 0;

signals:
    void willSleep();
    void didWake();
    void screenLockChanged(bool locked);
};

}  // namespace tide::platform
