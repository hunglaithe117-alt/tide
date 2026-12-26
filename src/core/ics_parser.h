// Turns an iCalendar file (RFC 5545) into feed items, one per event.
//
// The body is hostile input. Parsing is safe on any thread, and the work a recurrence rule can
// cause is bounded.
#pragma once

#include <QByteArray>
#include <QLocale>
#include <QTimeZone>

#include "core/types.h"

namespace tide::core {

// Only events in this window around the fetch time become items.
inline constexpr int kCalendarPastDays = 30;
inline constexpr int kCalendarFutureDays = 60;

struct IcsOptions {
    // The zone event times are shown in, and the meaning of times that name no zone.
    QTimeZone zone = QTimeZone::systemTimeZone();
    QLocale locale;
};

bool looksLikeCalendar(const QByteArray& body);

class IcsParser {
public:
    IcsParser() = delete;

    // Follows the contract of FeedParser::parse(), with format "ics". In addition:
    //  - an event keeps its guid when it is moved or edited; each occurrence of a recurring event
    //    has its own
    //  - a past event is dated at its start; an upcoming one counts as published now, soonest
    //    first, and its summary says when it takes place
    //  - rules finer than daily, or using BYWEEKNO, BYYEARDAY and the like, give only the first
    //    occurrence
    static ParseResult parse(const QByteArray& body, const HttpMeta& meta,
                             const IcsOptions& options = {});
};

// Parses whatever a feed address served: RSS, Atom, JSON Feed or a calendar.
ParseResult parseFeedDocument(const QByteArray& body, const HttpMeta& meta);

}  // namespace tide::core
