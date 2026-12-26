// Expands the date part of an iCalendar RRULE.
#pragma once

#include <QByteArray>
#include <QDate>
#include <QVector>

#include <functional>
#include <optional>

namespace tide::core {

struct RecurrenceRule {
    enum class Frequency { Daily, Weekly, Monthly, Yearly };
    struct WeekDay {
        int ordinal = 0;  // 2 = the second, -1 = the last, 0 = every one.
        int day = 1;      // Qt::Monday..Qt::Sunday
    };

    Frequency frequency = Frequency::Daily;
    int interval = 1;
    int count = 0;     // 0 = unlimited.
    QByteArray until;  // Raw UNTIL value, empty when absent. The caller knows the time zone.
    QVector<WeekDay> byDay;
    QVector<int> byMonthDay;
    QVector<int> byMonth;
    QVector<int> bySetPos;
    int weekStart = 1;

    // nullopt for a malformed rule and for parts that are not supported.
    static std::optional<RecurrenceRule> parse(const QByteArray& value);
};

// Calls `visit` with each occurrence from `start` to `to`, ascending, until it returns false.
// Occurrences before `from` may be left out. `budget` is the number of periods (days, weeks,
// months, years) that may still be looked at, shared by all rules of one file.
void expandRecurrence(const RecurrenceRule& rule, QDate start, QDate from, QDate to, int* budget,
                      const std::function<bool(QDate)>& visit);

}  // namespace tide::core
