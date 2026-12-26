// Readable forms of setting values.
#pragma once

#include <QString>
#include <QVariant>

namespace tide::ui {

QString minutesLabel(const QVariant& minutes);        // "5 minutes", "1 hour", "1 day"
QString hoursLabel(const QVariant& hours);            // "12 hours", "7 days"
QString daysLabel(const QVariant& days);              // "30 days"
QString articleLimitLabel(const QVariant& articles);  // "500 posts"; 0 is "No limit"
QString megabytesLabel(const QVariant& megabytes);    // "200 MB", "1 GB"
QString pixelsLabel(const QVariant& pixels);
QString bytesLabel(qint64 bytes);

}  // namespace tide::ui
