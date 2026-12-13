// Database::explain — the EXPLAIN QUERY PLAN entry point the plan tests use (02 §5).
//
// It lives beside the repositories rather than in database.cpp because it binds values through
// the same Statement class a repository executes with. A plan captured here therefore describes
// the statement production runs, binds included (T1.5 correction 1); a second binding path in
// database.cpp would be a second thing to keep in step.
#include <QStringList>

#include "storage/database.h"
#include "storage/repositories/prepared_query.h"
#include "storage/repositories/statement.h"

namespace tide::storage {

std::optional<StorageError> Database::explain(const QString& sql, const QVector<QVariant>& binds,
                                             QString* plan) {
    if (handle() == nullptr) {
        return StorageError{StorageErrorCode::Close, QStringLiteral("database is closed"),
                            QStringLiteral("EXPLAIN QUERY PLAN")};
    }

    // Column 3 of EXPLAIN QUERY PLAN is the human-readable `detail` text; the plans are pinned
    // from exactly these strings.
    PreparedQuery explained;
    explained.sql = QStringLiteral("EXPLAIN QUERY PLAN ") + sql;
    explained.binds = binds;

    Statement statement(*this, explained, "EXPLAIN QUERY PLAN");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bindAll(explained.binds)) {
        return failure;
    }

    QStringList lines;
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) {
            return failure;
        }
        if (!row) {
            break;
        }
        lines << statement.text(3);
    }
    *plan = lines.join(QLatin1Char('\n'));
    return std::nullopt;
}

}  // namespace tide::storage
