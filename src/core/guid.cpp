#include "core/guid.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QLatin1Char>
#include <QLatin1String>

#include "core/url.h"

namespace tide::core {
namespace {

QString sha256Hex(const QString& text) {
    return QString::fromLatin1(
        QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256).toHex());
}

}  // namespace

QString articleGuid(const QString& publisherGuid, const QUrl& url, const QString& title,
                    const QString& author, bool hasParsedDate, qint64 rawPublishedAt) {
    const QString guid = publisherGuid.trimmed();
    if (guid.size() > kMaxGuidLength) return QLatin1String("tide-g-") + sha256Hex(guid);
    if (!guid.isEmpty()) return guid;

    const QString urlKey = canonicalUrlKey(url.toString(QUrl::FullyEncoded));
    if (!urlKey.isEmpty()) return QLatin1String("tide-u-") + sha256Hex(urlKey).left(32);

    const QString date = hasParsedDate ? QString::number(rawPublishedAt) : QString();
    return QLatin1String("tide-f-") +
           sha256Hex(title + QLatin1Char('\n') + author + QLatin1Char('\n') + date).left(32);
}

}  // namespace tide::core
