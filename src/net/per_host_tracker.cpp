#include "net/per_host_tracker.h"

namespace tide::net {

QString canonicalHostKey(const QUrl& url) {
    const QString ace = url.host(QUrl::FullyEncoded).toLower();
    return ace.endsWith(QLatin1Char('.')) ? ace.chopped(1) : ace;
}

void PerHostTracker::acquire(const QString& host, qint64 nowMs) {
    State& state = hosts_[host];
    ++state.active;
    state.lastStartMs = nowMs;
}

void PerHostTracker::release(const QString& host) {
    const auto it = hosts_.find(host);
    if (it != hosts_.end() && it->active > 0) --it->active;
}

void PerHostTracker::forgetIdle(qint64 beforeMs) {
    hosts_.removeIf([beforeMs](const QHash<QString, State>::iterator& it) {
        return it->active == 0 && it->lastStartMs < beforeMs;
    });
}

QStringList PerHostTracker::activeHosts() const {
    QStringList result;
    for (auto it = hosts_.cbegin(); it != hosts_.cend(); ++it) {
        if (it->active > 0) result.append(it.key());
    }
    result.sort();
    return result;
}

}  // namespace tide::net
