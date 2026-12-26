#include "ui/list/article_row.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QLocale>

namespace tide::ui {
namespace {

QString translate(const char* text) { return QCoreApplication::translate("ArticleRow", text); }

}  // namespace

DateGroup dateGroupFor(qint64 publishedAt, qint64 now, const QTimeZone& zone) {
    const QDate today = QDateTime::fromSecsSinceEpoch(now, zone).date();
    const QDate day = QDateTime::fromSecsSinceEpoch(publishedAt, zone).date();
    const qint64 age = day.daysTo(today);
    // A feed's clock can run ahead of ours.
    if (age <= 0) return {today.toJulianDay(), translate("Today")};
    if (age == 1) return {day.toJulianDay(), translate("Yesterday")};
    if (age <= kDayGroups) {
        return {day.toJulianDay(), QLocale().toString(day, QStringLiteral("ddd, d MMM"))};
    }
    // Years are far below any Julian day number, so the two kinds of key never meet.
    if (day.year() == today.year()) {
        return {day.year(), translate("Earlier in %1").arg(day.year())};
    }
    return {day.year(), QString::number(day.year())};
}

QString shortTime(qint64 publishedAt, qint64 now, const QTimeZone& zone) {
    const qint64 age = now - publishedAt;
    if (age < 60) return translate("now");
    if (age < 3600) return translate("%1 min").arg(age / 60);
    const QDateTime time = QDateTime::fromSecsSinceEpoch(publishedAt, zone);
    const qint64 days = time.date().daysTo(QDateTime::fromSecsSinceEpoch(now, zone).date());
    if (days <= 0) return translate("%1 h").arg(age / 3600);
    if (days <= kDayGroups) return QLocale().toString(time.time(), QLocale::ShortFormat);
    return QLocale().toString(time.date(), QStringLiteral("d MMM"));
}

}  // namespace tide::ui
