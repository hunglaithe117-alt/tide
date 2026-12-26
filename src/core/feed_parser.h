// Turns a downloaded feed body into a ParsedFeed: RSS 0.9x/1.0/2.0, Atom and JSON Feed.
//
// The body is hostile input. Parsing is a pure function of its arguments, safe to run on any
// thread, and reports every rejection as a value.
#pragma once

#include <QByteArray>
#include <QtGlobal>

#include "core/types.h"

namespace tide::core {

inline constexpr qsizetype kMaxFeedBytes = 10 * 1024 * 1024;
inline constexpr int kMaxFeedItems = 300;
inline constexpr int kMaxSummaryLength = 400;

class FeedParser {
public:
    FeedParser() = delete;

    // On failure `ok` is false and `error` is a short reason that never quotes the body.
    //
    // On success:
    //  - items are newest first, at most kMaxFeedItems; items without a date count as fetched now
    //  - ParsedItem::guid is final (publisher guid or fallback) and never empty
    //  - ParsedItem::html is NOT sanitized; titles, authors and summaries are plain text
    //  - every URL is absolute http(s) or empty
    //  - dates more than a day after meta.fetchedAt are clamped to it; rawPublishedAt keeps the
    //    original. fetchedAt == 0 turns clamping off
    static ParseResult parse(const QByteArray& body, const HttpMeta& meta);
};

}  // namespace tide::core
