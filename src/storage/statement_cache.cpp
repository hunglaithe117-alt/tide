#include "storage/statement_cache.h"

// tide_storage is the only target allowed to include this (01 §2).
#include <sqlite3.h>

namespace tide::storage {
namespace {

std::size_t slotOf(StmtId id) noexcept { return static_cast<std::size_t>(id); }

bool isSlot(StmtId id) noexcept { return slotOf(id) < kStmtIdCount; }

StorageError sqliteFailure(StorageErrorCode code, sqlite3* db, const QString& context) {
    return StorageError{code, QString::fromUtf8(sqlite3_errmsg(db)), context};
}

}  // namespace

ScopedStmtReset::ScopedStmtReset(sqlite3_stmt* statement) noexcept : statement_(statement) {}

ScopedStmtReset::~ScopedStmtReset() {
    if (statement_ == nullptr) {
        return;
    }
    // The return values are the previous execution's error, which the caller already has; the
    // statement is reset and unbound either way.
    sqlite3_reset(statement_);
    sqlite3_clear_bindings(statement_);
}

sqlite3_stmt* ScopedStmtReset::get() const noexcept { return statement_; }

StatementCache::StatementCache(sqlite3* db) noexcept : db_(db), statements_{} {}

StatementCache::~StatementCache() { finalizeAll(); }

std::optional<StorageError> StatementCache::prepare(StmtId id, const char* sql) {
    if (!isSlot(id)) {
        return StorageError{StorageErrorCode::Statement,
                            QStringLiteral("statement slot %1 is outside the cache")
                                .arg(slotOf(id)),
                            QStringLiteral("prepare")};
    }
    sqlite3_stmt*& slot = statements_[slotOf(id)];
    if (slot != nullptr) {
        return std::nullopt;  // Prepared once and cached for the life of the connection.
    }
    if (sqlite3_prepare_v2(db_, sql, -1, &slot, nullptr) != SQLITE_OK) {
        slot = nullptr;
        return sqliteFailure(StorageErrorCode::Statement, db_, QString::fromLatin1(sql));
    }
    return std::nullopt;
}

sqlite3_stmt* StatementCache::get(StmtId id) const noexcept {
    if (!isSlot(id)) {
        return nullptr;
    }
    return statements_[slotOf(id)];
}

std::optional<StorageError> StatementCache::reset(StmtId id) {
    sqlite3_stmt* statement = get(id);
    if (statement == nullptr) {
        return StorageError{StorageErrorCode::Statement,
                            QStringLiteral("statement slot %1 is not prepared").arg(slotOf(id)),
                            QStringLiteral("reset")};
    }
    // sqlite3_reset reports the error of the step that made the statement give up, if any. The
    // statement is reset regardless, so a caller that already handled the error can ignore it.
    const int rc = sqlite3_reset(statement);
    sqlite3_clear_bindings(statement);
    if (rc != SQLITE_OK) {
        return sqliteFailure(StorageErrorCode::Statement, db_, QStringLiteral("reset"));
    }
    return std::nullopt;
}

std::optional<StorageError> StatementCache::finalize(StmtId id) {
    if (!isSlot(id)) {
        return StorageError{StorageErrorCode::Statement,
                            QStringLiteral("statement slot %1 is outside the cache")
                                .arg(slotOf(id)),
                            QStringLiteral("finalize")};
    }
    sqlite3_stmt*& slot = statements_[slotOf(id)];
    if (slot == nullptr) {
        return std::nullopt;
    }
    // finalize returns the last step's error; the memory is released either way.
    const int rc = sqlite3_finalize(slot);
    slot = nullptr;
    if (rc != SQLITE_OK) {
        return StorageError{StorageErrorCode::Statement, QString::fromUtf8(sqlite3_errstr(rc)),
                            QStringLiteral("finalize")};
    }
    return std::nullopt;
}

void StatementCache::finalizeAll() noexcept {
    for (sqlite3_stmt*& statement : statements_) {
        if (statement != nullptr) {
            sqlite3_finalize(statement);
            statement = nullptr;
        }
    }
}

std::size_t StatementCache::size() const noexcept {
    std::size_t count = 0;
    for (const sqlite3_stmt* statement : statements_) {
        if (statement != nullptr) {
            ++count;
        }
    }
    return count;
}

}  // namespace tide::storage
