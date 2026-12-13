// Prepared-statement cache and its reset guard (02 §4.2).
//
// Every sqlite3_stmt* the engine owns lives here, keyed by a StmtId, so there is exactly one
// finalize path (StatementCache::finalizeAll) and no repository can forget one. ScopedStmtReset
// is the RAII half: a statement that was stepped is reset and its bindings cleared on scope
// exit, so an early return or a `continue` cannot leak a binding into the next execution.
#pragma once

#include <array>
#include <cstddef>
#include <optional>

#include "storage/database.h"

struct sqlite3;
struct sqlite3_stmt;

namespace tide::storage {

// 02 §4.2 — keys of the statement table. Phase 1 caches the two integrity checks that
// Database::integrityCheck() runs; repositories append their own entries here as they land,
// and kStmtIdCount keeps the array in step with the enum.
enum class StmtId : std::size_t {
    IntegrityCheck = 0,   // PRAGMA integrity_check
    FtsIntegrityCheck,    // INSERT INTO article_fts(article_fts) VALUES('integrity-check')
    Count,
};

inline constexpr std::size_t kStmtIdCount = static_cast<std::size_t>(StmtId::Count);

// 02 §4.2 — resets a statement and clears its bindings when the guard leaves scope. The
// statement itself stays prepared and cached; only its execution state is cleared.
class ScopedStmtReset {
public:
    explicit ScopedStmtReset(sqlite3_stmt* statement) noexcept;
    ~ScopedStmtReset();

    ScopedStmtReset(const ScopedStmtReset&) = delete;
    ScopedStmtReset& operator=(const ScopedStmtReset&) = delete;
    ScopedStmtReset(ScopedStmtReset&&) = delete;
    ScopedStmtReset& operator=(ScopedStmtReset&&) = delete;

    sqlite3_stmt* get() const noexcept;

private:
    sqlite3_stmt* statement_;
};

class StatementCache {
public:
    explicit StatementCache(sqlite3* db) noexcept;
    ~StatementCache();

    StatementCache(const StatementCache&) = delete;
    StatementCache& operator=(const StatementCache&) = delete;
    StatementCache(StatementCache&&) = delete;
    StatementCache& operator=(StatementCache&&) = delete;

    // Prepares the statement for `id` on first use; later calls are a no-op. The SQL is passed
    // in by the caller that owns the query, so this class stays free of schema knowledge.
    std::optional<StorageError> prepare(StmtId id, const char* sql);

    // Nullptr when `id` has not been prepared.
    sqlite3_stmt* get(StmtId id) const noexcept;

    // sqlite3_reset + sqlite3_clear_bindings: the statement returns to "ready to bind" state.
    std::optional<StorageError> reset(StmtId id);

    std::optional<StorageError> finalize(StmtId id);

    // Finalizes every cached statement. Called before sqlite3_close_v2() (02 §4.2), because a
    // close with live statements turns the handle into an unusable zombie instead of failing.
    void finalizeAll() noexcept;

    std::size_t size() const noexcept;

private:
    sqlite3* db_;
    std::array<sqlite3_stmt*, kStmtIdCount> statements_;
};

}  // namespace tide::storage
