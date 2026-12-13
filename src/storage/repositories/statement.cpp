#include "storage/repositories/statement.h"

#include <utility>

// tide_storage is the only target allowed to include this (01 §2).
#include <sqlite3.h>

namespace tide::storage {
namespace {

StorageError bindError(sqlite3* db, const QString& context) {
    return StorageError{StorageErrorCode::Statement, QString::fromUtf8(sqlite3_errmsg(db)),
                        context};
}

StorageError prepareError(sqlite3* db, const QString& context) {
    return StorageError{StorageErrorCode::Statement, QString::fromUtf8(sqlite3_errmsg(db)),
                        context};
}

}  // namespace

Statement::Statement(Database& db, const PreparedQuery& query, const char* context)
    : Statement(db, query.sql.toUtf8(), context) {}

Statement::Statement(Database& db, const QString& sql, const char* context)
    : Statement(db, sql.toUtf8(), context) {}

Statement::Statement(Database& db, const char* sql, const char* context)
    : Statement(db, QByteArray(sql), context) {}

Statement::Statement(Database& db, const QByteArray& sql, const char* context)
    : db_(db.handle()), context_(QString::fromLatin1(context)) {
    const int rc = sqlite3_prepare_v2(db_, sql.constData(), static_cast<int>(sql.size()),
                                      &statement_, nullptr);
    if (rc != SQLITE_OK) {
        failure_ = prepareError(db_, context_);
        statement_ = nullptr;
    }
}

Statement::~Statement() {
    if (statement_ != nullptr) {
        sqlite3_finalize(statement_);
    }
}

std::optional<StorageError> Statement::bind(int index, qint64 value) {
    if (sqlite3_bind_int64(statement_, index, value) != SQLITE_OK) {
        return bindFailure("bind int64");
    }
    return std::nullopt;
}

std::optional<StorageError> Statement::bind(int index, int value) {
    if (sqlite3_bind_int(statement_, index, value) != SQLITE_OK) {
        return bindFailure("bind int");
    }
    return std::nullopt;
}

std::optional<StorageError> Statement::bind(int index, double value) {
    if (sqlite3_bind_double(statement_, index, value) != SQLITE_OK) {
        return bindFailure("bind double");
    }
    return std::nullopt;
}

std::optional<StorageError> Statement::bind(int index, bool value) {
    return bind(index, static_cast<int>(value ? 1 : 0));
}

std::optional<StorageError> Statement::bind(int index, const QString& value) {
    // SQLITE_TRANSIENT copies the buffer: `utf8` dies with this frame and the statement may step
    // after it. A null QString binds SQL NULL, which is what an unset optional column needs.
    if (value.isNull()) {
        return bindNull(index);
    }
    const QByteArray utf8 = value.toUtf8();
    if (sqlite3_bind_text(statement_, index, utf8.constData(), -1, SQLITE_TRANSIENT) != SQLITE_OK) {
        return bindFailure("bind text");
    }
    return std::nullopt;
}

std::optional<StorageError> Statement::bind(int index, const QByteArray& value) {
    if (value.isNull()) {
        return bindNull(index);
    }
    if (sqlite3_bind_blob(statement_, index, value.constData(), static_cast<int>(value.size()),
                          SQLITE_TRANSIENT)
        != SQLITE_OK) {
        return bindFailure("bind blob");
    }
    return std::nullopt;
}

std::optional<StorageError> Statement::bindNull(int index) {
    if (sqlite3_bind_null(statement_, index) != SQLITE_OK) {
        return bindFailure("bind null");
    }
    return std::nullopt;
}

std::optional<StorageError> Statement::bindAll(const QVector<QVariant>& values) {
    int index = 1;
    for (const QVariant& value : values) {
        std::optional<StorageError> failure;
        switch (value.typeId()) {
            case QMetaType::Bool:
                failure = bind(index, value.toBool());
                break;
            case QMetaType::Int:
                failure = bind(index, value.toInt());
                break;
            case QMetaType::LongLong:
                failure = bind(index, value.toLongLong());
                break;
            case QMetaType::Double:
                failure = bind(index, value.toDouble());
                break;
            case QMetaType::QByteArray:
                failure = bind(index, value.toByteArray());
                break;
            case QMetaType::QString:
                failure = bind(index, value.toString());
                break;
            case QMetaType::UnknownType:
                failure = bindNull(index);
                break;
            default:
                return StorageError{StorageErrorCode::Statement,
                                    QStringLiteral("unsupported bind type '%1'")
                                        .arg(QString::fromLatin1(value.typeName() == nullptr
                                                                     ? "unknown"
                                                                     : value.typeName())),
                                    context_};
        }
        if (failure.has_value()) {
            return failure;
        }
        ++index;
    }
    return std::nullopt;
}

std::optional<StorageError> Statement::step(bool* row) {
    *row = false;
    if (stepFailure_.has_value()) {
        return stepFailure_;
    }
    const int rc = sqlite3_step(statement_);
    if (rc == SQLITE_ROW) {
        *row = true;
        return std::nullopt;
    }
    if (rc == SQLITE_DONE) {
        return std::nullopt;
    }
    stepFailure_ = StorageError{StorageErrorCode::Statement,
                                QString::fromUtf8(sqlite3_errmsg(db_)), context_};
    return stepFailure_;
}

QString Statement::text(int column) const {
    const unsigned char* value = sqlite3_column_text(statement_, column);
    if (value == nullptr) {
        return {};
    }
    return QString::fromUtf8(reinterpret_cast<const char*>(value));
}

QByteArray Statement::blob(int column) const {
    const void* value = sqlite3_column_blob(statement_, column);
    const int size = sqlite3_column_bytes(statement_, column);
    if (value == nullptr || size <= 0) {
        return {};
    }
    return QByteArray(static_cast<const char*>(value), size);
}

qint64 Statement::integer64(int column) const {
    return sqlite3_column_int64(statement_, column);
}

int Statement::integer(int column) const {
    return sqlite3_column_int(statement_, column);
}

double Statement::real(int column) const {
    return sqlite3_column_double(statement_, column);
}

bool Statement::boolean(int column) const {
    return sqlite3_column_int(statement_, column) != 0;
}

bool Statement::isNull(int column) const {
    return sqlite3_column_type(statement_, column) == SQLITE_NULL;
}

std::optional<StorageError> Statement::bindFailure(const char* operation) {
    return bindError(db_, QStringLiteral("%1 (%2)").arg(context_, QString::fromLatin1(operation)));
}

int changesOnConnection(Database& db) {
    return sqlite3_changes(db.handle());
}

qint64 lastInsertRowId(Database& db) {
    return sqlite3_last_insert_rowid(db.handle());
}

}  // namespace tide::storage
