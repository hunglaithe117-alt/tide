// The rows of the article list and the date groups that divide them.
#pragma once

#include <QString>
#include <QTimeZone>

#include <variant>

#include "core/types.h"

namespace tide::ui {

// A stretch of the list under one heading: a day for recent posts, a year for older ones.
struct DateGroup {
    // Equal for two articles exactly when they share a heading.
    qint64 key = 0;
    QString label;
};

// Posts up to this many days old get a heading per day.
inline constexpr int kDayGroups = 30;

DateGroup dateGroupFor(qint64 publishedAt, qint64 now, const QTimeZone& zone);

// "5 min", "3 h", "14:05" or "12 Mar", whatever the row's heading leaves open.
QString shortTime(qint64 publishedAt, qint64 now, const QTimeZone& zone);

struct DateHeaderRow {
    DateGroup group;
};

struct ArticleRow {
    ArticleListItem item;
    QString imageUrl;
    // One of the copies listed under an expanded article.
    bool isDuplicate = false;
    bool isExpanded = false;
};

using ListRow = std::variant<DateHeaderRow, ArticleRow>;

}  // namespace tide::ui
