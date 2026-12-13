// A statement prepared for the length of one repository call (02 §4.2).
//
// StatementCache owns the long-lived statements whose key is a fixed StmtId; these are the
// per-call ones a repository names by its own SQL. Preparing per call costs microseconds and
// keeps the cache's enum frozen, which is the trade this layer makes: no repository holds a
// statement across commands, so close() can never find one it did not finalize.
//
// Every failure is a StorageError value, never an exception: the house style (T1.3) is that the
// engine's command body is the only place an exception is caught, so a repository error travels
// to the caller as a value the caller can attach context to.
#pragma once

#include <QByteArray>
#include <QString>
#include <QVariant>
#include <QVector>

#include <optional>

#include "storage/database.h"
#include "storage/repositories/prepared_query.h"

struct sqlite3;
struct sqlite3_stmt;

namespace tide::storage {

class Statement {
public:
    Statement(Database& db, const PreparedQuery& query, const char* context);
    Statement(Database& db, const QString& sql, const char* context);
    Statement(Database& db, const QByteArray& sql, const char* context);
    Statement(Database& db, const char* sql, const char* context);
    ~Statement();

    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    Statement(Statement&&) = delete;
    Statement& operator=(Statement&&) = delete;

    // Has a value when prepare itself failed. Nothing else may be called on the statement then.
    std::optional<StorageError> failure() const noexcept { return failure_; }

    // Binds one value. Indices are 1-based, matching SQLite's own parameter numbering.
    std::optional<StorageError> bind(int index, qint64 value);
    std::optional<StorageError> bind(int index, int value);
    std::optional<StorageError> bind(int index, double value);
    std::optional<StorageError> bind(int index, bool value);
    std::optional<StorageError> bind(int index, const QString& value);
    std::optional<StorageError> bind(int index, const QByteArray& value);
    std::optional<StorageError> bindNull(int index);

    // Binds a PreparedQuery's values in order, starting at parameter 1.
    std::optional<StorageError> bindAll(const QVector<QVariant>& values);

    // One sqlite3_step(). `row` is true on SQLITE_ROW and false on SQLITE_DONE; anything else is
    // recorded and returned as an error. A statement that failed stays failed: later steps
    // return the same error rather than masking it with SQLITE_DONE.
    std::optional<StorageError> step(bool* row);

    // Column readers for the current row. `column` is 0-based.
    QString text(int column) const;
    QByteArray blob(int column) const;
    qint64 integer64(int column) const;
    int integer(int column) const;
    double real(int column) const;
    bool boolean(int column) const;
    bool isNull(int column) const;

private:
    std::optional<StorageError> bindFailure(const char* operation);

    sqlite3* db_ = nullptr;
    sqlite3_stmt* statement_ = nullptr;
    QString context_;
    std::optional<StorageError> failure_;
    std::optional<StorageError> stepFailure_;
};

// Rows the last statement changed on this connection (T1.5 step 3: classify an existing guid as
// updated when the upsert's DO UPDATE ... WHERE touched it, unchanged when it reported 0).
// Triggers fired by the statement are not counted, which is what makes the classification exact.
int changesOnConnection(Database& db);

// rowid of the last successful INSERT on this connection.
qint64 lastInsertRowId(Database& db);

}  // namespace tide::storage
