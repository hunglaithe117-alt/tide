#include "net/retry_after.h"

#include <QDateTime>
#include <QLocale>
#include <QTimeZone>

#include <algorithm>

namespace tide::net {

std::optional<qint64> parseRetryAfter(const QByteArray& header, qint64 nowEpochSeconds) {
    const QByteArray value = header.trimmed();
    if (value.isEmpty()) return std::nullopt;

    bool isNumber = false;
    const qint64 seconds = value.toLongLong(&isNumber);
    if (isNumber) {
        if (seconds < 0) return std::nullopt;
        return seconds;
    }

    // The C locale, because the day and month names are English whatever the user's language.
    QDateTime date = QLocale::c().toDateTime(QString::fromLatin1(value),
                                             QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'"));
    if (!date.isValid()) return std::nullopt;
    date.setTimeZone(QTimeZone::utc());
    return std::max<qint64>(0, date.toSecsSinceEpoch() - nowEpochSeconds);
}

}  // namespace tide::net
