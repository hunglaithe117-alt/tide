#include "core/feed_items.h"

#include <algorithm>
#include <limits>
#include <numeric>
#include <string>

#include "core/date_parser.h"
#include "core/feed_parser.h"
#include "core/guid.h"
#include "core/log.h"

namespace tide::core {
namespace {

constexpr qint64 kFutureTolerance = 24 * 60 * 60;

bool isTooFarAhead(qint64 date, qint64 fetchedAt) {
    return fetchedAt > 0 && date > fetchedAt + kFutureTolerance;
}

}  // namespace

std::optional<qint64> firstFeedDate(const QVector<QString>& candidates) {
    for (const QString& candidate : candidates) {
        const std::optional<qint64> parsed = parseFeedDate(candidate);
        if (parsed && *parsed > 0) return parsed;
    }
    return std::nullopt;
}

QVector<qsizetype> newestItems(const QVector<std::optional<qint64>>& dates, qint64 fetchedAt) {
    // Rank by the date the article will be stored with: undated items get the fetch time.
    const qint64 now = fetchedAt > 0 ? fetchedAt : std::numeric_limits<qint64>::max();
    const auto effective = [&](qsizetype index) {
        const std::optional<qint64>& date = dates.at(index);
        return date && !isTooFarAhead(*date, fetchedAt) ? *date : now;
    };
    QVector<qsizetype> order(dates.size());
    std::iota(order.begin(), order.end(), qsizetype{0});
    std::stable_sort(order.begin(), order.end(), [&](qsizetype left, qsizetype right) {
        return effective(left) > effective(right);
    });
    if (order.size() > kMaxFeedItems) order.resize(kMaxFeedItems);
    return order;
}

bool finishItem(ParsedItem* item, const std::optional<qint64>& date, qint64 fetchedAt) {
    item->hasParsedDate = date.has_value();
    item->rawPublishedAt = date.value_or(0);
    const bool clamped = date && isTooFarAhead(*date, fetchedAt);
    item->publishedAt = clamped ? fetchedAt : item->rawPublishedAt;
    item->guid = articleGuid(item->guid, item->url, item->title, item->author, item->hasParsedDate,
                             item->rawPublishedAt);
    return clamped;
}

bool hasContent(const ParsedItem& item) {
    return !item.guid.isEmpty() || !item.url.isEmpty() || !item.title.isEmpty() ||
           !item.html.isEmpty() || !item.summary.isEmpty() || !item.enclosures.isEmpty();
}

void logClampedDates(int count, const HttpMeta& meta) {
    if (count == 0) return;
    logUrl(Logger::get("parse"), spdlog::level::warn,
           "clamped " + std::to_string(count) + " future item dates", meta.finalUrl);
}

}  // namespace tide::core
