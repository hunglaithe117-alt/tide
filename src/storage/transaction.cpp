#include "storage/repositories/transaction.h"

#include <utility>

// tide_storage is the only target allowed to include this (01 §2).
#include <sqlite3.h>

namespace tide::storage {
namespace {

std::optional<StorageError> exec(sqlite3* db, const char* sql, const QString& context) {
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
    if (rc == SQLITE_OK) {
        return std::nullopt;
    }
    return StorageError{StorageErrorCode::Statement, QString::fromUtf8(sqlite3_errmsg(db)),
                        context};
}

}  // namespace

Transaction::Transaction(Database& db, const char* context)
    : db_(db.handle()), context_(QString::fromLatin1(context)) {
    failure_ = exec(db_, "BEGIN IMMEDIATE;", context_);
    // BEGIN itself failed, so this object opened nothing. Marking it finished keeps the
    // destructor from issuing a ROLLBACK against a transaction the caller already had open.
    finished_ = failure_.has_value();
}

Transaction::~Transaction() {
    if (!finished_) {
        rollback();
    }
}

std::optional<StorageError> Transaction::commit() {
    if (failure_.has_value()) {
        return failure_;
    }
    if (finished_) {
        return std::nullopt;
    }
    // commit() may fail (SQLITE_BUSY on a deferred write); the transaction then stays open and
    // the destructor rolls it back, which is why finished_ is only set on success.
    if (auto failure = exec(db_, "COMMIT;", context_)) {
        return failure;
    }
    finished_ = true;
    return std::nullopt;
}

void Transaction::rollback() noexcept {
    if (db_ == nullptr || finished_) {
        return;
    }
    // The rollback of a transaction that already failed must not surface a second error: the
    // caller already has the first one and this path runs from a destructor.
    sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
    finished_ = true;
}

}  // namespace tide::storage
