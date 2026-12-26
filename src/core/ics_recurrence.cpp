#include "core/ics_recurrence.h"

#include <algorithm>
#include <cstdlib>

namespace tide::core {
namespace {

constexpr int kMaxListLength = 64;
constexpr int kMaxInterval = 10'000;

using Frequency = RecurrenceRule::Frequency;

int dayFromName(const QByteArray& name) {
    static const QList<QByteArray> names{"MO", "TU", "WE", "TH", "FR", "SA", "SU"};
    return static_cast<int>(names.indexOf(name)) + 1;
}

// Comma-separated integers whose absolute value is 1..limit.
bool parseNumbers(const QByteArray& text, int limit, QVector<int>* numbers) {
    const QList<QByteArray> parts = text.split(',');
    if (parts.size() > kMaxListLength) return false;
    for (const QByteArray& part : parts) {
        bool ok = false;
        const int number = part.trimmed().toInt(&ok);
        if (!ok || number == 0 || number > limit || number < -limit) return false;
        numbers->append(number);
    }
    return true;
}

bool parseWeekDays(const QByteArray& text, QVector<RecurrenceRule::WeekDay>* days) {
    const QList<QByteArray> parts = text.split(',');
    if (parts.size() > kMaxListLength) return false;
    for (const QByteArray& raw : parts) {
        const QByteArray part = raw.trimmed();
        RecurrenceRule::WeekDay day;
        day.day = dayFromName(part.right(2));
        if (day.day == 0) return false;
        if (part.size() > 2) {
            bool ok = false;
            day.ordinal = part.chopped(2).toInt(&ok);
            if (!ok || day.ordinal == 0 || std::abs(day.ordinal) > 53) return false;
        }
        days->append(day);
    }
    return true;
}

bool allows(const QVector<int>& list, int value) { return list.isEmpty() || list.contains(value); }

bool matchesMonthDay(const RecurrenceRule& rule, QDate date) {
    return rule.byMonthDay.isEmpty() || rule.byMonthDay.contains(date.day())
           || rule.byMonthDay.contains(date.day() - date.daysInMonth() - 1);
}

// `first`..`last` is the span ordinals count in: a month, or a year.
bool matchesWeekDay(const RecurrenceRule& rule, QDate date, QDate first, QDate last) {
    if (rule.byDay.isEmpty()) return true;
    const int day = date.dayOfWeek();
    for (const RecurrenceRule::WeekDay& wanted : rule.byDay) {
        if (wanted.day != day) continue;
        if (wanted.ordinal == 0) return true;
        const qint64 position = wanted.ordinal > 0 ? first.daysTo(date) / 7 + 1
                                                   : -(date.daysTo(last) / 7 + 1);
        if (position == wanted.ordinal) return true;
    }
    return false;
}

void addMatching(const RecurrenceRule& rule, QDate from, QDate to, QDate first, QDate last,
                 QVector<QDate>* dates) {
    for (QDate date = from; date <= to; date = date.addDays(1)) {
        if (matchesMonthDay(rule, date) && matchesWeekDay(rule, date, first, last)) {
            dates->append(date);
        }
    }
}

void addMonth(const RecurrenceRule& rule, QDate first, int startDay, QVector<QDate>* dates) {
    const QDate last = first.addDays(first.daysInMonth() - 1);
    if (rule.byDay.isEmpty() && rule.byMonthDay.isEmpty()) {
        // A month without the 31st has no occurrence.
        if (startDay <= last.day()) dates->append(first.addDays(startDay - 1));
        return;
    }
    addMatching(rule, first, last, first, last, dates);
}

struct Period {
    QDate begin;
    QVector<QDate> dates;  // Ascending.
};

Period periodAt(const RecurrenceRule& rule, QDate start, qint64 index) {
    Period period;
    const qint64 step = index * rule.interval;
    switch (rule.frequency) {
        case Frequency::Daily: {
            const QDate date = start.addDays(step);
            period.begin = date;
            const QDate first(date.year(), date.month(), 1);
            if (allows(rule.byMonth, date.month())) {
                addMatching(rule, date, date, first, first.addDays(first.daysInMonth() - 1),
                            &period.dates);
            }
            break;
        }
        case Frequency::Weekly: {
            const int offset = (start.dayOfWeek() - rule.weekStart + 7) % 7;
            period.begin = start.addDays(step * 7 - offset);
            for (int day = 0; day < 7; ++day) {
                const QDate date = period.begin.addDays(day);
                const bool wanted =
                    rule.byDay.isEmpty()
                        ? date.dayOfWeek() == start.dayOfWeek()
                        : std::any_of(rule.byDay.cbegin(), rule.byDay.cend(),
                                      [&](const auto& item) { return item.day == date.dayOfWeek(); });
                if (wanted && allows(rule.byMonth, date.month())) period.dates.append(date);
            }
            break;
        }
        case Frequency::Monthly:
            period.begin = QDate(start.year(), start.month(), 1).addMonths(static_cast<int>(step));
            if (period.begin.isValid() && allows(rule.byMonth, period.begin.month())) {
                addMonth(rule, period.begin, start.day(), &period.dates);
            }
            break;
        case Frequency::Yearly: {
            const int year = start.year() + static_cast<int>(step);
            period.begin = QDate(year, 1, 1);
            if (!period.begin.isValid()) break;
            if (rule.byMonth.isEmpty() && !rule.byDay.isEmpty() && rule.byMonthDay.isEmpty()) {
                const QDate last(year, 12, 31);
                addMatching(rule, period.begin, last, period.begin, last, &period.dates);
                break;
            }
            for (int month = 1; month <= 12; ++month) {
                const bool wanted = !rule.byMonth.isEmpty() ? rule.byMonth.contains(month)
                                    : !rule.byMonthDay.isEmpty() || month == start.month();
                if (wanted) addMonth(rule, QDate(year, month, 1), start.day(), &period.dates);
            }
            break;
        }
    }
    if (!rule.bySetPos.isEmpty()) {
        QVector<QDate> chosen;
        const int size = static_cast<int>(period.dates.size());
        for (int i = 0; i < size; ++i) {
            if (rule.bySetPos.contains(i + 1) || rule.bySetPos.contains(i - size)) {
                chosen.append(period.dates.at(i));
            }
        }
        period.dates = chosen;
    }
    return period;
}

// Whole periods between the dates, rounded down.
qint64 periodsBetween(Frequency frequency, QDate start, QDate end) {
    switch (frequency) {
        case Frequency::Daily: return start.daysTo(end);
        case Frequency::Weekly: return start.daysTo(end) / 7;
        case Frequency::Monthly:
            return (end.year() - start.year()) * 12 + end.month() - start.month() - 1;
        case Frequency::Yearly: return end.year() - start.year() - 1;
    }
    return 0;
}

}  // namespace

std::optional<RecurrenceRule> RecurrenceRule::parse(const QByteArray& value) {
    RecurrenceRule rule;
    bool hasFrequency = false;
    const QList<QByteArray> parts = value.toUpper().split(';');
    for (const QByteArray& part : parts) {
        if (part.trimmed().isEmpty()) continue;
        const qsizetype equals = part.indexOf('=');
        if (equals < 0) return std::nullopt;
        const QByteArray key = part.left(equals).trimmed();
        const QByteArray text = part.mid(equals + 1).trimmed();
        bool ok = true;
        if (key == "FREQ") {
            hasFrequency = true;
            if (text == "DAILY") rule.frequency = Frequency::Daily;
            else if (text == "WEEKLY") rule.frequency = Frequency::Weekly;
            else if (text == "MONTHLY") rule.frequency = Frequency::Monthly;
            else if (text == "YEARLY") rule.frequency = Frequency::Yearly;
            else ok = false;
        } else if (key == "INTERVAL") {
            rule.interval = text.toInt(&ok);
            ok = ok && rule.interval >= 1 && rule.interval <= kMaxInterval;
        } else if (key == "COUNT") {
            rule.count = text.toInt(&ok);
            ok = ok && rule.count >= 1;
        } else if (key == "UNTIL") {
            rule.until = text;
        } else if (key == "BYDAY") {
            ok = parseWeekDays(text, &rule.byDay);
        } else if (key == "BYMONTHDAY") {
            ok = parseNumbers(text, 31, &rule.byMonthDay);
        } else if (key == "BYMONTH") {
            ok = parseNumbers(text, 12, &rule.byMonth);
        } else if (key == "BYSETPOS") {
            ok = parseNumbers(text, 366, &rule.bySetPos);
        } else if (key == "WKST") {
            rule.weekStart = dayFromName(text);
            ok = rule.weekStart > 0;
        } else {
            ok = key.startsWith("X-");
        }
        if (!ok) return std::nullopt;
    }
    if (!hasFrequency) return std::nullopt;
    return rule;
}

void expandRecurrence(const RecurrenceRule& rule, QDate start, QDate from, QDate to, int* budget,
                      const std::function<bool(QDate)>& visit) {
    if (!start.isValid() || start > to) return;
    // The first event always happens, even when the rule itself would not produce it.
    if (!visit(start)) return;
    int seen = 1;
    qint64 index = 0;
    // Counting needs every occurrence from the first one; otherwise start close to the window.
    if (rule.count == 0 && from > start) {
        index = std::max<qint64>(0, periodsBetween(rule.frequency, start, from) / rule.interval - 1);
    }
    for (;; ++index) {
        if ((*budget)-- <= 0) return;
        const Period period = periodAt(rule, start, index);
        if (!period.begin.isValid() || period.begin > to) return;
        for (const QDate date : period.dates) {
            if (date <= start) continue;
            if (date > to || (rule.count > 0 && seen >= rule.count)) return;
            ++seen;
            if (!visit(date)) return;
        }
        if (rule.count > 0 && seen >= rule.count) return;
    }
}

}  // namespace tide::core
