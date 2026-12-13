// One SQL statement with its bound values, as a value object.
//
// Repositories build a PreparedQuery and execute it through Statement, so the exact SQL text and
// the exact bind values a page query runs with are the same pair a test hands to
// Database::explain() (T1.5 correction 1). Placeholders are numbered (?1, ?2, …) and `binds` is
// in that order, one entry per placeholder.
//
// The only thing ever formatted into `sql` is a fragment chosen by a closed enum — an index name,
// a scope's WHERE shape, an ORDER BY. Every value that came from a user, a feed, or the database
// is a bind.
#pragma once

#include <QString>
#include <QVariant>
#include <QVector>

namespace tide::storage {

struct PreparedQuery {
    QString sql;
    QVector<QVariant> binds;
};

}  // namespace tide::storage
