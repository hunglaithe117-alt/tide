// Item selection and finishing shared by the XML and JSON feed parsers.
#pragma once

#include <QString>
#include <QVector>
#include <QtGlobal>

#include <optional>

#include "core/types.h"

namespace tide::core {

// A usable date from the first candidate that parses. Epoch zero and earlier is what broken
// generators print for "no date", so it counts as missing.
std::optional<qint64> firstFeedDate(const QVector<QString>& candidates);

// Indices of the items to keep, newest first, feed order on ties. `dates` has one entry per item.
// Choosing before the items are built keeps a feed with a million tiny items cheap.
QVector<qsizetype> newestItems(const QVector<std::optional<qint64>>& dates, qint64 fetchedAt);

// Fills the date fields (clamping future dates) and replaces `item->guid` with the final guid.
// Returns true when the date was clamped.
bool finishItem(ParsedItem* item, const std::optional<qint64>& date, qint64 fetchedAt);

// False for an item that carries nothing to show.
bool hasContent(const ParsedItem& item);

// One line per feed, not per item.
void logClampedDates(int count, const HttpMeta& meta);

}  // namespace tide::core
