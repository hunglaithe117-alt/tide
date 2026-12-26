// Active request count and last start time per host, for one lane.
#pragma once

#include <QHash>
#include <QString>
#include <QStringList>
#include <QUrl>

namespace tide::net {

// Lowercase ASCII (punycode) host, so "Example.com" and "example.com" share one slot.
QString canonicalHostKey(const QUrl& url);

class PerHostTracker {
public:
    int active(const QString& host) const { return hosts_.value(host).active; }

    // -1 when the host has not been used yet.
    qint64 lastStartMs(const QString& host) const { return hosts_.value(host).lastStartMs; }

    void acquire(const QString& host, qint64 nowMs);
    void release(const QString& host);

    // Forgets idle hosts whose last request started before `beforeMs`.
    void forgetIdle(qint64 beforeMs);

    QStringList activeHosts() const;

private:
    struct State {
        int active = 0;
        qint64 lastStartMs = -1;
    };
    QHash<QString, State> hosts_;
};

}  // namespace tide::net
