// The single SQLite connection: open, pragma set, statement cache, shutdown.
//
// Exactly one Database exists per process and it belongs to the storage thread, so every entry
// point here is single-threaded by contract. `sqlite3_open_v2` is called only from open();
// every fatal condition is a StorageError *value* rather than an exception or qFatal, so
// `--smoke` and the fatal-diagnostic dialog can both surface it.
//
// Ordering invariant: open() is only ever called while the single-instance lock is held. It
// may migrate and it enables WAL, so two processes racing here is not a case this class
// defends against.
#pragma once

#include <QString>
#include <QVariant>
#include <QVector>

#include <cstddef>
#include <memory>
#include <optional>

struct sqlite3;

namespace tide::storage {

class StatementCache;

// Why startup gave up. The code is a stable identifier for tests; the message always carries
// sqlite3_errmsg() when SQLite produced one.
enum class StorageErrorCode {
    Open,             // sqlite3_open_v2 refused the path
    Pragma,           // a pragma did not take effect (readback mismatch)
    Fts5Missing,      // this SQLite build has no FTS5
    SchemaTooNew,     // the file was written by a newer build
    Migration,        // a migration failed and was rolled back
    MigrationTable,   // the compiled-in migration list is malformed
    ResourceMissing,  // :/migrations/*.sql is absent from the binary
    Statement,        // a cached statement could not be prepared, reset or finalized
    Integrity,        // integrity_check or the FTS5 integrity-check failed
    Checkpoint,       // wal_checkpoint could not complete
    Close,            // sqlite3_close_v2 failed, or the handle was already closed
};

struct StorageError {
    StorageErrorCode code;
    QString message;  // User-facing; safe to print in a fatal diagnostic.
    QString context;  // What was being attempted, e.g. "migration 2 (002_x)".
};

// PRAGMA wal_checkpoint modes. Shutdown truncates so the next start opens an empty log; a
// maintenance pass can checkpoint passively without waiting for readers.
enum class WalCheckpoint { Passive, Full, Restart, Truncate };

// The connection pragmas as read back from the live connection. open() checks them on every
// open; tests assert the same struct rather than reaching for sqlite3.
struct PragmaReport {
    QString journalMode;  // "wal"
    int synchronous = 0;  // 1 = NORMAL
    int busyTimeout = 0;  // milliseconds
    int foreignKeys = 0;
    int trustedSchema = 0;
    int tempStore = 0;    // 2 = MEMORY
    int cacheSize = 0;    // negative = KiB; -32000 is 32 MB
    int autoVacuum = 0;   // 2 = INCREMENTAL
};

// Registers the Qt resource bundle compiled into tide_storage. A static library's resource
// translation unit is only linked into a binary when something references its initialiser,
// so open() calls this and every binary that opens a database can read
// :/migrations/001_init.sql — including a test binary that never opens one, if it calls this.
void initStorageResources();

class Database {
public:
    // Opens (creating the file when absent), applies and reads back the connection pragmas, and
    // asserts the startup invariants. Returns std::nullopt with `error` filled on any fatal
    // condition; the handle is never handed out half-initialised.
    //
    // `error` must not be null. Migrations are not run here: the caller drives MigrationRunner
    // so a test can inject a different table over the same open path.
    static std::optional<Database> open(const QString& path, StorageError* error);

    // Opens an existing database without ever writing to it, for a second process that reads next
    // to a running app. Exempt from the single-instance rule above. Never creates or migrates:
    // fails when the file is missing or its schema is not exactly the one this build knows.
    //
    // A WAL reader needs the -shm file. When the app is not running SQLite creates an empty
    // -wal/-shm pair, so the folder must be writable then; the database file is not touched.
    static std::optional<Database> openReadOnly(const QString& path, StorageError* error);

    ~Database();

    Database(Database&& other) noexcept;
    Database& operator=(Database&& other) noexcept;
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    sqlite3* handle() const noexcept;
    const QString& path() const noexcept;

    // Live prepared statements on this handle, walked with sqlite3_next_stmt, for tests. It
    // counts everything SQLite reports, including statements SQLite creates for itself: FTS5
    // keeps its shadow-table statements prepared for the life of the connection, so the number
    // stays above zero once a migrated database has been written to, while every statement this
    // class owns is gone.
    int statementCount() const noexcept;

    // Re-reads the pragma set from the live connection. open() uses this to verify what it
    // applied; a reopened file is checked the same way.
    std::optional<StorageError> readPragmas(PragmaReport* report) const;

    // meta.schema_version, 0 when the meta table does not exist. A fresh database has no tables
    // at all, which is why sqlite_master is probed first.
    std::optional<StorageError> schemaVersion(int* version) const;

    // PRAGMA integrity_check plus the FTS5 external-content consistency check. The FTS5 half is
    // skipped on a database that has no article_fts yet (pre-migration).
    std::optional<StorageError> integrityCheck();

    std::optional<StorageError> walCheckpoint(WalCheckpoint mode);

    // EXPLAIN QUERY PLAN for a statement and the exact binds it runs with. One line per plan
    // row, joined with '\n'. Defined in repositories/database_explain.cpp so that it binds
    // values through the same Statement a repository executes with: a plan captured here is the
    // plan production gets.
    std::optional<StorageError> explain(const QString& sql, const QVector<QVariant>& binds,
                                        QString* plan);

    // Finalizes the statement cache and closes the handle. Refuses (and leaves the handle
    // usable) while the cache still holds a statement, because closing then would leave a zombie
    // connection rather than an error.
    std::optional<StorageError> close();

    // Finalizes every cached statement. The cache-backed path of close(), exposed so a test can
    // watch the count drop without naming a sqlite3 type.
    std::optional<StorageError> finalizeStatements();

private:
    Database(sqlite3* handle, QString path);

    std::optional<StorageError> applyPragmas();
    std::optional<StorageError> isFreshDatabase(bool* fresh) const;
    std::optional<StorageError> hasTable(const char* name, bool* present) const;

    sqlite3* handle_;
    QString path_;
    std::unique_ptr<StatementCache> statements_;
};

}  // namespace tide::storage
