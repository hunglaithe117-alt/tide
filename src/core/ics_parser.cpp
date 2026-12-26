#include "core/ics_parser.h"

#include <QDateTime>
#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <utility>

#include "core/feed_parser.h"
#include "core/guid.h"
#include "core/ics_recurrence.h"
#include "core/scrape_text.h"
#include "core/url.h"
#include "core/xml_text.h"

namespace tide::core {
namespace {

constexpr int kMaxEvents = 50'000;
constexpr int kMaxOccurrencesPerEvent = 100;
constexpr int kRecurrenceBudget = 200'000;
constexpr qsizetype kMaxTextLength = 64 * 1024;
constexpr int kMaxDescriptionLength = 1000;
constexpr qint64 kDaySeconds = 86'400;

struct Property {
    QByteArray name;  // Uppercase.
    QHash<QByteArray, QByteArray> parameters;
    QByteArray value;
};

// Joins folded lines. This happens on bytes because a fold may split a UTF-8 character.
class LineReader {
public:
    explicit LineReader(const QByteArray& body) : body_(body) {
        if (body_.startsWith("\xEF\xBB\xBF")) position_ = 3;
    }

    bool next(QByteArray* line) {
        if (position_ >= body_.size()) return false;
        *line = physicalLine();
        while (position_ < body_.size()
               && (body_.at(position_) == ' ' || body_.at(position_) == '\t')) {
            ++position_;
            line->append(physicalLine());
        }
        return true;
    }

private:
    QByteArray physicalLine() {
        qsizetype end = body_.indexOf('\n', position_);
        if (end < 0) end = body_.size();
        qsizetype length = end - position_;
        if (length > 0 && body_.at(end - 1) == '\r') --length;
        QByteArray line = body_.mid(position_, length);
        position_ = end + 1;
        return line;
    }

    const QByteArray& body_;
    qsizetype position_ = 0;
};

// Splits "NAME;PARAM=\"a:b\";PARAM=c:value".
std::optional<Property> parseProperty(const QByteArray& line) {
    Property property;
    bool quoted = false;
    qsizetype partStart = 0;
    const auto takePart = [&](qsizetype end) {
        const QByteArray part = line.mid(partStart, end - partStart);
        partStart = end + 1;
        if (property.name.isEmpty()) {
            property.name = part.trimmed().toUpper();
            return;
        }
        const qsizetype equals = part.indexOf('=');
        if (equals < 0) return;
        QByteArray value = part.mid(equals + 1);
        if (value.size() >= 2 && value.startsWith('"') && value.endsWith('"')) {
            value = value.mid(1, value.size() - 2);
        }
        property.parameters.insert(part.left(equals).trimmed().toUpper(), value);
    };
    for (qsizetype i = 0; i < line.size(); ++i) {
        const char character = line.at(i);
        if (character == '"') quoted = !quoted;
        if (quoted) continue;
        if (character == ';') {
            takePart(i);
        } else if (character == ':') {
            takePart(i);
            property.value = line.mid(i + 1);
            return property.name.isEmpty() ? std::nullopt : std::optional(property);
        }
    }
    return std::nullopt;
}

QString unescaped(const QByteArray& value) {
    const QString raw = QString::fromUtf8(value.left(kMaxTextLength));
    QString text;
    text.reserve(raw.size());
    for (qsizetype i = 0; i < raw.size(); ++i) {
        if (raw.at(i) != QLatin1Char('\\') || i + 1 == raw.size()) {
            text += raw.at(i);
            continue;
        }
        const QChar next = raw.at(++i);
        text += next == QLatin1Char('n') || next == QLatin1Char('N') ? QLatin1Char('\n') : next;
    }
    return text;
}

struct When {
    enum class Kind { None, Date, Utc, Zoned, Floating };
    Kind kind = Kind::None;
    QDate date;
    QTime time{0, 0};
    QTimeZone zone;  // Zoned only.

    bool isSet() const { return kind != Kind::None; }
    bool isDate() const { return kind == Kind::Date; }

    When on(QDate other) const {
        When moved = *this;
        moved.date = other;
        return moved;
    }
};

struct Event {
    QByteArray uid;
    QString title;
    QString description;
    QString location;
    QString organizer;
    QUrl url;
    QUrl meetingUrl;
    When start;
    When end;
    std::optional<qint64> duration;
    When recurrenceId;
    std::optional<RecurrenceRule> rule;
    QVector<When> extraDates;
    QVector<When> excludedDates;
    bool cancelled = false;
};

struct Calendar {
    QString title;
    QString description;
    std::optional<int> ttlMinutes;
    QVector<Event> events;
    // For zones the system does not know: the winter offset their VTIMEZONE states.
    QHash<QByteArray, int> zoneOffsets;
    QByteArray defaultZone;
    bool complete = false;
};

// "P1DT2H30M", "-PT15M", "P2W". Months do not exist in this grammar.
std::optional<qint64> parseDuration(const QByteArray& value) {
    static const QRegularExpression pattern(QStringLiteral(
        "^([+-]?)P(?:(\\d{1,4})W)?(?:(\\d{1,5})D)?"
        "(?:T(?:(\\d{1,5})H)?(?:(\\d{1,6})M)?(?:(\\d{1,8})S)?)?$"));
    const auto match = pattern.match(QString::fromLatin1(value.trimmed().toUpper()));
    if (!match.hasMatch()) return std::nullopt;
    const auto part = [&](int index) { return match.captured(index).toLongLong(); };
    const qint64 seconds = part(2) * 7 * kDaySeconds + part(3) * kDaySeconds + part(4) * 3600
                           + part(5) * 60 + part(6);
    return match.captured(1) == QLatin1String("-") ? -seconds : seconds;
}

// Reads the file into events. Dates that name a zone need the VTIMEZONE blocks, which may follow
// the events, so they are resolved in a second pass over the kept properties.
class Reader {
public:
    Reader(const QByteArray& body, const IcsOptions& options) : body_(body), options_(options) {}

    Calendar read() {
        LineReader lines(body_);
        QByteArray line;
        QVector<QByteArray> stack;
        QVector<QVector<Property>> rawEvents;
        QByteArray zoneId;
        while (lines.next(&line)) {
            const std::optional<Property> property = parseProperty(line);
            if (!property) continue;
            if (property->name == "BEGIN") {
                const QByteArray component = property->value.trimmed().toUpper();
                if (stack.size() >= 16) break;
                stack.append(component);
                if (component == "VEVENT") {
                    if (rawEvents.size() >= kMaxEvents) break;
                    rawEvents.append(QVector<Property>{});
                }
                if (component == "VTIMEZONE") zoneId.clear();
                continue;
            }
            if (property->name == "END") {
                const QByteArray component = property->value.trimmed().toUpper();
                if (component == "VCALENDAR") calendar_.complete = true;
                if (!stack.isEmpty() && stack.constLast() == component) stack.removeLast();
                continue;
            }
            if (stack.isEmpty()) continue;
            const QByteArray& component = stack.constLast();
            // Only the event's own properties: an alarm inside it has a DESCRIPTION as well.
            if (component == "VEVENT") {
                rawEvents.last().append(*property);
            } else if (component == "VCALENDAR") {
                readCalendarProperty(*property);
            } else if (component == "VTIMEZONE" && property->name == "TZID") {
                zoneId = property->value;
            } else if (component == "STANDARD" && property->name == "TZOFFSETTO") {
                readZoneOffset(zoneId, property->value.trimmed());
            }
        }
        // A file cut off inside an event: the last one is half read.
        if (stack.contains("VEVENT") && !rawEvents.isEmpty()) rawEvents.removeLast();

        fallbackZone_ = calendar_.defaultZone.isEmpty() ? options_.zone
                                                        : zoneFor(calendar_.defaultZone);
        for (const QVector<Property>& properties : std::as_const(rawEvents)) {
            Event event = readEvent(properties);
            if (event.start.isSet()) calendar_.events.append(std::move(event));
        }
        return std::move(calendar_);
    }

    qint64 epochOf(const When& when) const {
        const QTimeZone zone = when.kind == When::Kind::Utc     ? QTimeZone::utc()
                               : when.kind == When::Kind::Zoned ? when.zone
                               : when.isDate()                  ? options_.zone
                                                                : fallbackZone_;
        return QDateTime(when.date, when.time, zone).toSecsSinceEpoch();
    }

    When parseWhen(const QByteArray& text, const Property& property) {
        static const QRegularExpression pattern(QStringLiteral(
            "^(\\d{4})(\\d{2})(\\d{2})(?:T(\\d{2})(\\d{2})(\\d{2})?(Z?))?$"));
        const auto match = pattern.match(QString::fromLatin1(text.trimmed().toUpper()));
        if (!match.hasMatch()) return {};
        const auto part = [&](int index) { return match.captured(index).toInt(); };
        When when;
        when.date = QDate(part(1), part(2), part(3));
        if (!when.date.isValid()) return {};
        if (match.capturedLength(4) == 0) {
            when.kind = When::Kind::Date;
            return when;
        }
        when.time = QTime(part(4), part(5), std::min(part(6), 59));  // 60 is a leap second.
        if (!when.time.isValid()) return {};
        const QByteArray zoneId = property.parameters.value("TZID");
        if (match.captured(7) == QLatin1String("Z")) {
            when.kind = When::Kind::Utc;
        } else if (!zoneId.isEmpty()) {
            when.kind = When::Kind::Zoned;
            when.zone = zoneFor(zoneId);
        } else {
            when.kind = When::Kind::Floating;
        }
        return when;
    }

private:
    void readCalendarProperty(const Property& property) {
        if (property.name == "X-WR-CALNAME" || (property.name == "NAME" && calendar_.title.isEmpty())) {
            calendar_.title = collapseWhitespace(unescaped(property.value), 500);
        } else if (property.name == "X-WR-CALDESC") {
            calendar_.description = collapseWhitespace(unescaped(property.value),
                                                       kMaxDescriptionLength);
        } else if (property.name == "X-WR-TIMEZONE") {
            calendar_.defaultZone = property.value.trimmed();
        } else if (property.name == "REFRESH-INTERVAL" || property.name == "X-PUBLISHED-TTL") {
            const std::optional<qint64> seconds = parseDuration(property.value);
            if (seconds && *seconds >= 60) {
                calendar_.ttlMinutes = static_cast<int>(std::min<qint64>(*seconds / 60, 1440));
            }
        }
    }

    void readZoneOffset(const QByteArray& zoneId, const QByteArray& text) {
        static const QRegularExpression pattern(QStringLiteral("^([+-])(\\d{2})(\\d{2})"));
        const auto match = pattern.match(QString::fromLatin1(text));
        if (zoneId.isEmpty() || !match.hasMatch()) return;
        const int seconds = match.captured(2).toInt() * 3600 + match.captured(3).toInt() * 60;
        if (seconds > 14 * 3600) return;
        calendar_.zoneOffsets.insert(zoneId,
                                     match.captured(1) == QLatin1String("-") ? -seconds : seconds);
    }

    QTimeZone zoneFor(const QByteArray& id) {
        const auto cached = zones_.constFind(id);
        if (cached != zones_.cend()) return *cached;
        QTimeZone zone = findZone(id);
        if (!zone.isValid()) zone = options_.zone;
        zones_.insert(id, zone);
        return zone;
    }

    QTimeZone findZone(const QByteArray& id) const {
        if (id.size() > 256) return {};
        QTimeZone zone(id);
        if (zone.isValid()) return zone;
        const QByteArray fromWindows = QTimeZone::windowsIdToDefaultIanaId(id);
        if (!fromWindows.isEmpty()) return QTimeZone(fromWindows);
        // Some programs prefix the name: "/freeassociation.sourceforge.net/Europe/Paris".
        const QList<QByteArray> parts = id.split('/');
        for (qsizetype keep = std::min<qsizetype>(3, parts.size()); keep >= 2; --keep) {
            zone = QTimeZone(parts.mid(parts.size() - keep).join('/'));
            if (zone.isValid()) return zone;
        }
        const auto offset = calendar_.zoneOffsets.constFind(id);
        return offset == calendar_.zoneOffsets.cend() ? QTimeZone() : QTimeZone(*offset);
    }

    void readDates(const Property& property, QVector<When>* dates) {
        const QList<QByteArray> values = property.value.split(',');
        for (const QByteArray& value : values) {
            // An RDATE may be a period, "start/end".
            const When when = parseWhen(value.left(value.indexOf('/')), property);
            if (when.isSet() && dates->size() < 5000) dates->append(when);
        }
    }

    Event readEvent(const QVector<Property>& properties) {
        Event event;
        for (const Property& property : properties) {
            const QByteArray& name = property.name;
            if (name == "UID") {
                event.uid = property.value.trimmed();
            } else if (name == "SUMMARY") {
                event.title = collapseWhitespace(unescaped(property.value), 1000);
            } else if (name == "DESCRIPTION") {
                event.description = unescaped(property.value).trimmed();
            } else if (name == "LOCATION") {
                event.location = collapseWhitespace(unescaped(property.value), 1000);
            } else if (name == "ORGANIZER") {
                event.organizer = QString::fromUtf8(property.parameters.value("CN")).trimmed();
            } else if (name == "URL") {
                event.url = webUrl(property.value);
            } else if (name == "X-GOOGLE-CONFERENCE" || name == "CONFERENCE") {
                event.meetingUrl = webUrl(property.value);
            } else if (name == "DTSTART") {
                event.start = parseWhen(property.value, property);
            } else if (name == "DTEND") {
                event.end = parseWhen(property.value, property);
            } else if (name == "DURATION") {
                event.duration = parseDuration(property.value);
            } else if (name == "RECURRENCE-ID") {
                event.recurrenceId = parseWhen(property.value, property);
            } else if (name == "RRULE") {
                event.rule = RecurrenceRule::parse(property.value);
            } else if (name == "RDATE") {
                readDates(property, &event.extraDates);
            } else if (name == "EXDATE") {
                readDates(property, &event.excludedDates);
            } else if (name == "STATUS") {
                event.cancelled = property.value.trimmed().toUpper() == "CANCELLED";
            }
        }
        return event;
    }

    static QUrl webUrl(const QByteArray& value) {
        const QUrl url(QString::fromUtf8(value.trimmed()));
        return canonicalUrlKey(url.toString()).isEmpty() ? QUrl() : url;
    }

    const QByteArray body_;
    const IcsOptions& options_;
    Calendar calendar_;
    QTimeZone fallbackZone_;
    QHash<QByteArray, QTimeZone> zones_;
};

// Names one occurrence independently of how the file spells its time.
QString occurrenceKey(const When& when, const Reader& reader) {
    if (when.isDate()) return when.date.toString(QStringLiteral("yyyyMMdd"));
    if (when.kind == When::Kind::Floating) {
        // Without the reader's zone, so that travelling does not duplicate events.
        return QDateTime(when.date, when.time).toString(QStringLiteral("yyyyMMdd'T'HHmmss"));
    }
    return QDateTime::fromSecsSinceEpoch(reader.epochOf(when), QTimeZone::utc())
        .toString(QStringLiteral("yyyyMMdd'T'HHmmss'Z'"));
}

struct Occurrence {
    const Event* event = nullptr;
    When start;
    qint64 startAt = 0;
    qint64 length = 0;
    QString key;  // Empty for an event that does not repeat.
};

qint64 lengthOf(const Event& event, const Reader& reader) {
    qint64 length = event.start.isDate() ? kDaySeconds : 0;
    if (event.end.isSet() && event.start.isDate() && event.end.isDate()) {
        length = event.start.date.daysTo(event.end.date) * kDaySeconds;
    } else if (event.end.isSet()) {
        length = reader.epochOf(event.end) - reader.epochOf(event.start);
    } else if (event.duration) {
        length = *event.duration;
    }
    return std::clamp<qint64>(length, 0, 366 * kDaySeconds);
}

QString timeText(const Occurrence& occurrence, const IcsOptions& options) {
    const QLocale& locale = options.locale;
    const auto dateText = [&](QDate date) { return locale.toString(date, QLocale::LongFormat); };
    const QString dash = QStringLiteral(" \u2013 ");
    if (occurrence.start.isDate()) {
        const QDate first = occurrence.start.date;
        const QDate last = first.addDays(std::max<qint64>(occurrence.length / kDaySeconds, 1) - 1);
        return last > first ? dateText(first) + dash + dateText(last) : dateText(first);
    }
    const QDateTime start = QDateTime::fromSecsSinceEpoch(occurrence.startAt, options.zone);
    const QDateTime end = start.addSecs(occurrence.length);
    const auto clock = [&](const QDateTime& at) {
        return locale.toString(at.time(), QLocale::ShortFormat);
    };
    QString text = dateText(start.date()) + QLatin1String(", ") + clock(start);
    if (occurrence.length == 0) return text;
    text += dash;
    if (end.date() != start.date()) text += dateText(end.date()) + QLatin1String(", ");
    return text + clock(end);
}

ParsedItem itemFrom(const Occurrence& occurrence, const IcsOptions& options, qint64 now, int rank) {
    static const QRegularExpression markup(
        QStringLiteral("<(?:br|p|a|b|i|u|ul|ol|li|div|span|html|table)(?:\\s[^<>]*)?/?>"),
        QRegularExpression::CaseInsensitiveOption);
    const Event& event = *occurrence.event;
    ParsedItem item;
    item.title = event.title;
    item.author = event.organizer;
    item.url = event.url.isEmpty() ? event.meetingUrl : event.url;

    const QString when = timeText(occurrence, options);
    item.summary = when;
    item.html = QLatin1String("<p><strong>") + when.toHtmlEscaped() + QLatin1String("</strong></p>");
    if (!event.location.isEmpty()) {
        item.summary += QStringLiteral(" \u00B7 ") + event.location;
        item.html += linkedTextHtml(event.location);
    }
    const bool isHtml = event.description.contains(markup);
    if (!event.description.isEmpty()) {
        item.summary += QStringLiteral(" \u00B7 ")
                        + (isHtml ? htmlToPlainText(event.description, kMaxSummaryLength)
                                  : event.description);
        item.html += isHtml ? QLatin1String("<div>") + event.description + QLatin1String("</div>")
                            : linkedTextHtml(event.description);
    }
    if (!event.meetingUrl.isEmpty()) {
        item.html += linkedTextHtml(event.meetingUrl.toString(QUrl::FullyEncoded));
    }
    item.summary = collapseWhitespace(item.summary, kMaxSummaryLength);
    if (item.title.isEmpty()) item.title = collapseWhitespace(item.summary, 100);

    item.rawPublishedAt = occurrence.startAt;
    if (occurrence.startAt <= now) {
        item.hasParsedDate = true;
        item.publishedAt = occurrence.startAt;
    } else {
        // One second apart, so that the soonest event sorts first.
        item.publishedAt = now - rank;
    }
    QString guid;
    if (!event.uid.isEmpty()) {
        guid = QLatin1String("ics:") + QString::fromUtf8(event.uid);
        if (!occurrence.key.isEmpty()) guid += QLatin1Char('/') + occurrence.key;
    }
    item.guid = articleGuid(guid, QUrl(), event.title, event.organizer, true, occurrence.startAt);
    return item;
}

QVector<Occurrence> occurrencesIn(const Calendar& calendar, Reader& reader, qint64 now,
                                  const IcsOptions& options) {
    const qint64 windowStart = now - kCalendarPastDays * kDaySeconds;
    const qint64 windowEnd = now + kCalendarFutureDays * kDaySeconds;
    const QDate lastDay =
        QDateTime::fromSecsSinceEpoch(windowEnd, options.zone).date().addDays(1);

    // Edited occurrences replace the ones their series would produce.
    QSet<QPair<QByteArray, QString>> replaced;
    for (const Event& event : calendar.events) {
        if (event.recurrenceId.isSet()) {
            replaced.insert({event.uid, occurrenceKey(event.recurrenceId, reader)});
        }
    }

    QVector<Occurrence> found;
    int budget = kRecurrenceBudget;
    for (const Event& event : calendar.events) {
        const qint64 length = lengthOf(event, reader);
        const auto add = [&](const When& start, const QString& key) {
            const qint64 startAt = reader.epochOf(start);
            if (startAt + length < windowStart || startAt > windowEnd) return false;
            found.append({&event, start, startAt, length, key});
            return true;
        };
        if (event.recurrenceId.isSet()) {
            if (!event.cancelled) add(event.start, occurrenceKey(event.recurrenceId, reader));
            continue;
        }
        if (event.cancelled) continue;
        if (!event.rule && event.extraDates.isEmpty()) {
            add(event.start, QString());
            continue;
        }

        QSet<QString> excluded;
        for (const When& date : event.excludedDates) excluded.insert(occurrenceKey(date, reader));
        int added = 0;
        const auto addToSeries = [&](const When& start) {
            const QString key = occurrenceKey(start, reader);
            if (excluded.contains(key) || replaced.contains({event.uid, key})) return;
            excluded.insert(key);  // An RDATE may repeat what the rule produced.
            if (add(start, key)) ++added;
        };
        if (event.rule) {
            const When until = reader.parseWhen(event.rule->until, Property{});
            const qint64 untilAt = until.isSet() ? reader.epochOf(until) : 0;
            const QDate firstDay = QDateTime::fromSecsSinceEpoch(windowStart - length, options.zone)
                                       .date()
                                       .addDays(-1);
            expandRecurrence(*event.rule, event.start.date, firstDay, lastDay, &budget,
                             [&](QDate date) {
                                 const When start = event.start.on(date);
                                 if (until.isDate() ? date > until.date
                                                    : until.isSet()
                                                          && reader.epochOf(start) > untilAt) {
                                     return false;
                                 }
                                 addToSeries(start);
                                 return added < kMaxOccurrencesPerEvent;
                             });
        } else {
            addToSeries(event.start);
        }
        for (const When& date : event.extraDates) {
            if (added >= kMaxOccurrencesPerEvent) break;
            addToSeries(date);
        }
    }

    // Upcoming events first, soonest on top; then the past ones, latest on top.
    std::stable_sort(found.begin(), found.end(), [now](const Occurrence& a, const Occurrence& b) {
        const bool aAhead = a.startAt > now;
        const bool bAhead = b.startAt > now;
        if (aAhead != bAhead) return aAhead;
        return aAhead ? a.startAt < b.startAt : a.startAt > b.startAt;
    });
    return found;
}

}  // namespace

bool looksLikeCalendar(const QByteArray& body) {
    qsizetype start = body.startsWith("\xEF\xBB\xBF") ? 3 : 0;
    while (start < body.size() && start < 256
           && (body.at(start) == ' ' || body.at(start) == '\t' || body.at(start) == '\r'
               || body.at(start) == '\n')) {
        ++start;
    }
    return body.mid(start, 15).toUpper() == "BEGIN:VCALENDAR";
}

ParseResult IcsParser::parse(const QByteArray& body, const HttpMeta& meta,
                             const IcsOptions& options) {
    ParseResult result;
    if (body.size() > kMaxFeedBytes) {
        result.error = QStringLiteral("The calendar is too large");
        return result;
    }
    if (!looksLikeCalendar(body)) {
        result.error = QStringLiteral("Not a calendar");
        return result;
    }
    Reader reader(body.trimmed(), options);
    const Calendar calendar = reader.read();
    if (!calendar.complete && calendar.events.isEmpty()) {
        result.error = QStringLiteral("The calendar is incomplete");
        return result;
    }
    const qint64 now =
        meta.fetchedAt > 0 ? meta.fetchedAt : QDateTime::currentSecsSinceEpoch();

    result.ok = true;
    result.format = QStringLiteral("ics");
    result.feed.title = calendar.title;
    result.feed.description = calendar.description;
    result.feed.ttlMinutes = calendar.ttlMinutes;
    const QVector<Occurrence> occurrences = occurrencesIn(calendar, reader, now, options);
    QSet<QString> seen;
    for (const Occurrence& occurrence : occurrences) {
        const int rank = static_cast<int>(result.feed.items.size());
        if (rank >= kMaxFeedItems) break;
        ParsedItem item = itemFrom(occurrence, options, now, rank);
        if (seen.contains(item.guid)) continue;
        seen.insert(item.guid);
        result.feed.items.append(std::move(item));
    }
    return result;
}

ParseResult parseFeedDocument(const QByteArray& body, const HttpMeta& meta) {
    return looksLikeCalendar(body) ? IcsParser::parse(body, meta) : FeedParser::parse(body, meta);
}

}  // namespace tide::core
