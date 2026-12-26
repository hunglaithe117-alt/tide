#include "ui/settings/setting_labels.h"

#include <QCoreApplication>
#include <QLocale>

namespace tide::ui {
namespace {

QString plural(const char* one, const char* many, int count) {
    // No translation files are shipped, so the English plural is chosen here.
    const char* text = count == 1 ? one : many;
    return QCoreApplication::translate("Settings", text).arg(QLocale().toString(count));
}

}  // namespace

QString minutesLabel(const QVariant& minutes) {
    const int value = minutes.toInt();
    if (value >= 1440 && value % 1440 == 0) return plural("%1 day", "%1 days", value / 1440);
    if (value >= 60 && value % 60 == 0) return plural("%1 hour", "%1 hours", value / 60);
    return plural("%1 minute", "%1 minutes", value);
}

QString hoursLabel(const QVariant& hours) {
    const int value = hours.toInt();
    if (value > 24 && value % 24 == 0) return plural("%1 day", "%1 days", value / 24);
    return plural("%1 hour", "%1 hours", value);
}

QString daysLabel(const QVariant& days) {
    return plural("%1 day", "%1 days", days.toInt());
}

QString articleLimitLabel(const QVariant& articles) {
    const int value = articles.toInt();
    if (value == 0) return QCoreApplication::translate("Settings", "No limit");
    return plural("%1 post", "%1 posts", value);
}

QString megabytesLabel(const QVariant& megabytes) {
    const int value = megabytes.toInt();
    if (value >= 1000 && value % 1000 == 0) return QStringLiteral("%1 GB").arg(value / 1000);
    return QStringLiteral("%1 MB").arg(value);
}

QString pixelsLabel(const QVariant& pixels) {
    return QStringLiteral("%1 px").arg(pixels.toInt());
}

QString bytesLabel(qint64 bytes) {
    return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeSIFormat);
}

}  // namespace tide::ui
