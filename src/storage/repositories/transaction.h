// One write transaction on the storage thread (02 §3.2, §5.4).
//
// Ingest runs inside BEGIN IMMEDIATE .. COMMIT so a feed fetch is one atomic unit: a partly
// applied batch would leave articles without their enclosures and a feed counter that disagrees
// with its rows. The guard rolls back on scope exit, so an early `return failure` inside an
// ingest body cannot commit half a batch.
#pragma once

#include <QString>

#include <optional>

#include "storage/database.h"

struct sqlite3;

namespace tide::storage {

class Transaction {
public:
    // Opens BEGIN IMMEDIATE. A failure is reported by failure() and leaves the connection with
    // no transaction open, so the caller returns without a rollback.
    explicit Transaction(Database& db, const char* context);
    ~Transaction();

    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    Transaction(Transaction&&) = delete;
    Transaction& operator=(Transaction&&) = delete;

    std::optional<StorageError> failure() const noexcept { return failure_; }

    // COMMIT, or an error that leaves the transaction open for the destructor to roll back.
    std::optional<StorageError> commit();

private:
    void rollback() noexcept;

    sqlite3* db_ = nullptr;
    QString context_;
    std::optional<StorageError> failure_;
    bool finished_ = false;
};

}  // namespace tide::storage
