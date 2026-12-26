// Extracts articles from a web page that has no feed, using CSS selectors the user chose.
#pragma once

#include <QByteArray>
#include <QString>

#include "core/types.h"

namespace tide::core {

struct ScrapeRules {
    QString item;  // Required: one match per article.
    // The rest are looked up inside each match. An empty one uses the fallback.
    QString title;       // Fallback: the first heading, else the link's text.
    QString link;        // Fallback: the first link in the match or around it.
    QString summary;     // Fallback: the whole match.
    QString date;        // Fallback: a <time> element.
    QString image;       // Fallback: none.
    QString dateFormat;  // QDate format, such as "dd/MM/yyyy", for dates that are ambiguous.
};

struct ScrapeResult {
    enum class Status { Ok, NoMatch, NoContent, UnusablePage, InvalidSelector };
    Status status = Status::Ok;
    QString invalidField;  // InvalidSelector: "item", "title", ...
    int matches = 0;       // Before items without a title or link are dropped.
    ParsedFeed feed;       // Same contract as FeedParser: final guids, unsanitized HTML.
};

// Pure; safe on any thread. `meta.finalUrl` resolves relative links.
ScrapeResult scrapePage(const QByteArray& page, const ScrapeRules& rules, const HttpMeta& meta);

// A date inside running text: "Posted on December 24, 2026". `format` is tried first. A numeric
// date such as 03/04/2026 is refused without a format, because it has two readings.
std::optional<qint64> findDate(const QString& text, const QString& format = {});

}  // namespace tide::core
