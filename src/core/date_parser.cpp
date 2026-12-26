#include "core/date_parser.h"

#include <QByteArray>
#include <QChar>
#include <QDate>
#include <QLatin1String>
#include <QStringView>

#include <algorithm>
#include <iterator>

#include "core/log.h"

namespace tide::core {
namespace {

constexpr qsizetype kMaxDateLength = 128;

struct Zone {
    const char* name;
    int offsetMinutes;
};

constexpr Zone kZones[] = {
    {"Z", 0},      {"UT", 0},     {"UTC", 0},    {"GMT", 0},    {"EST", -300}, {"EDT", -240},
    {"CST", -360}, {"CDT", -300}, {"MST", -420}, {"MDT", -360}, {"PST", -480}, {"PDT", -420},
};

constexpr const char* kMonths[] = {"jan", "feb", "mar", "apr", "may", "jun",
                                   "jul", "aug", "sep", "oct", "nov", "dec"};

class Scanner {
public:
    explicit Scanner(QStringView text) : text_(text) {}

    bool atEnd() const { return position_ >= text_.size(); }
    QChar peek() const { return atEnd() ? QChar() : text_.at(position_); }

    bool skip(char character) {
        if (peek() != QLatin1Char(character)) return false;
        ++position_;
        return true;
    }

    void skipSpaces() {
        while (!atEnd() && peek().isSpace()) ++position_;
    }

    // Reads between `minimum` and `maximum` ASCII digits. `count` receives how many there were.
    std::optional<int> number(int minimum, int maximum, int* count = nullptr) {
        int value = 0;
        int digits = 0;
        while (digits < maximum && isDigit(peek())) {
            value = value * 10 + (peek().unicode() - u'0');
            ++position_;
            ++digits;
        }
        if (count != nullptr) *count = digits;
        if (digits < minimum) return std::nullopt;
        return value;
    }

    void skipDigits() {
        while (isDigit(peek())) ++position_;
    }

    QByteArray word() {
        QByteArray letters;
        while (!atEnd()) {
            const char16_t code = peek().unicode();
            const bool letter = (code >= u'a' && code <= u'z') || (code >= u'A' && code <= u'Z');
            if (!letter) break;
            letters.append(static_cast<char>(code));
            ++position_;
        }
        return letters;
    }

private:
    static bool isDigit(QChar character) {
        return character >= QLatin1Char('0') && character <= QLatin1Char('9');
    }

    QStringView text_;
    qsizetype position_ = 0;
};

struct Fields {
    QDate date;
    int hour = 0;
    int minute = 0;
    int second = 0;
    int offsetMinutes = 0;
};

// "HH:mm[:ss[.fraction]]"
bool scanTime(Scanner& scanner, Fields* fields) {
    const std::optional<int> hour = scanner.number(1, 2);
    if (!hour || !scanner.skip(':')) return false;
    const std::optional<int> minute = scanner.number(2, 2);
    if (!minute) return false;
    int second = 0;
    if (scanner.skip(':')) {
        const std::optional<int> parsed = scanner.number(2, 2);
        if (!parsed) return false;
        second = *parsed;
        if (scanner.skip('.') || scanner.skip(',')) scanner.skipDigits();
    }
    if (*hour > 23 || *minute > 59 || second > 60) return false;
    fields->hour = *hour;
    fields->minute = *minute;
    // Epoch time has no leap seconds.
    fields->second = std::min(second, 59);
    return true;
}

// "+07:00", "+0700", "+07", "EST", or nothing.
bool scanZone(Scanner& scanner, Fields* fields) {
    scanner.skipSpaces();
    if (scanner.atEnd()) return true;

    const bool negative = scanner.peek() == QLatin1Char('-');
    if (scanner.skip('+') || scanner.skip('-')) {
        const std::optional<int> hours = scanner.number(2, 2);
        if (!hours) return false;
        scanner.skip(':');
        int digits = 0;
        const int minutes = scanner.number(0, 2, &digits).value_or(0);
        if (digits == 1 || *hours > 14 || minutes > 59) return false;
        fields->offsetMinutes = (negative ? -1 : 1) * (*hours * 60 + minutes);
        return true;
    }

    const QByteArray name = scanner.word().toUpper();
    const auto* zone = std::find_if(std::begin(kZones), std::end(kZones),
                                    [&](const Zone& candidate) { return name == candidate.name; });
    if (zone == std::end(kZones)) {
        // Only ASCII letters get here, so the name is safe to log.
        Logger::get("parse")->debug("feed date has an unknown time zone '{}'",
                                    name.left(8).toStdString());
        return false;
    }
    fields->offsetMinutes = zone->offsetMinutes;
    return true;
}

std::optional<Fields> scanIso(QStringView text) {
    Scanner scanner(text);
    const std::optional<int> year = scanner.number(4, 4);
    if (!year || !scanner.skip('-')) return std::nullopt;
    const std::optional<int> month = scanner.number(2, 2);
    if (!month || !scanner.skip('-')) return std::nullopt;
    const std::optional<int> day = scanner.number(2, 2);
    if (!day) return std::nullopt;

    Fields fields;
    fields.date = QDate(*year, *month, *day);
    if (scanner.atEnd()) return fields;
    if (!scanner.skip('T') && !scanner.skip('t') && !scanner.skip(' ')) return std::nullopt;
    scanner.skipSpaces();
    if (!scanTime(scanner, &fields) || !scanZone(scanner, &fields)) return std::nullopt;
    scanner.skipSpaces();
    return scanner.atEnd() ? std::optional<Fields>(fields) : std::nullopt;
}

// RFC 2822: two-digit years below 50 are 20xx, and three-digit years count from 1900.
int fullYear(int year, int digits) {
    if (digits == 2) return year < 50 ? 2000 + year : 1900 + year;
    return digits == 3 ? 1900 + year : year;
}

std::optional<Fields> scanRfc822(QStringView text) {
    Scanner scanner(text);
    // The weekday is redundant and often wrong, so it is skipped rather than checked.
    if (!scanner.word().isEmpty()) {
        scanner.skip('.');
        scanner.skip(',');
        scanner.skipSpaces();
    }
    const std::optional<int> day = scanner.number(1, 2);
    if (!day) return std::nullopt;
    scanner.skipSpaces();
    scanner.skip('-');
    // Full month names are common, so only the first three letters count.
    const QByteArray monthName = scanner.word().left(3).toLower();
    const auto* month = std::find_if(std::begin(kMonths), std::end(kMonths),
                                     [&](const char* name) { return monthName == name; });
    if (month == std::end(kMonths)) return std::nullopt;
    scanner.skip('.');
    scanner.skip(',');
    scanner.skipSpaces();
    scanner.skip('-');
    int digits = 0;
    const std::optional<int> year = scanner.number(2, 4, &digits);
    if (!year) return std::nullopt;

    Fields fields;
    fields.date = QDate(fullYear(*year, digits),
                        static_cast<int>(std::distance(std::begin(kMonths), month)) + 1, *day);
    scanner.skip(',');
    scanner.skipSpaces();
    if (scanner.atEnd()) return fields;
    if (!scanTime(scanner, &fields) || !scanZone(scanner, &fields)) return std::nullopt;
    // Trailing text is a comment, as in "+0000 (UTC)".
    scanner.skipSpaces();
    if (!scanner.atEnd() && scanner.peek() != QLatin1Char('(')) return std::nullopt;
    return fields;
}

}  // namespace

std::optional<qint64> parseFeedDate(const QString& text) {
    const QStringView trimmed = QStringView(text).trimmed();
    if (trimmed.isEmpty() || trimmed.size() > kMaxDateLength) return std::nullopt;

    std::optional<Fields> fields = scanIso(trimmed);
    if (!fields) fields = scanRfc822(trimmed);
    if (!fields || !fields->date.isValid()) return std::nullopt;

    static const qint64 epochDay = QDate(1970, 1, 1).toJulianDay();
    const qint64 days = fields->date.toJulianDay() - epochDay;
    return days * 86400 + fields->hour * 3600 + fields->minute * 60 + fields->second -
           static_cast<qint64>(fields->offsetMinutes) * 60;
}

}  // namespace tide::core
