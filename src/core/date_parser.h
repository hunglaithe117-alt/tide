// Dates as feeds write them.
#pragma once

#include <QString>
#include <QtGlobal>

#include <optional>

namespace tide::core {

// Parses a feed date to UTC epoch seconds. Accepts RFC 3339 / ISO 8601 ("2024-01-02T03:04:05.6Z",
// "+07:00", or a plain date) and RFC 822 / 1123 / 2822 ("Tue, 02 Jan 2024 03:04:05 EST").
//
// A date without a zone is read as UTC. An unknown zone name fails instead of being taken for UTC,
// which would shift the article by hours without anyone noticing. The result does not depend on
// the clock, the locale or the machine's time zone.
std::optional<qint64> parseFeedDate(const QString& text);

}  // namespace tide::core
