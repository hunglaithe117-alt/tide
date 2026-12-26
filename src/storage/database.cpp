#include "storage/database.h"

#include <QByteArray>
#include <QFileInfo>

#include <array>
#include <utility>

#include <sqlite3.h>

#include "storage/migration_runner.h"
#include "storage/search_rank.h"
#include "storage/statement_cache.h"

namespace tide::storage {
namespace {

// Every SQLite failure carries sqlite3_errmsg(); a diagnostic that only says "failed" cannot
// be acted on.
StorageError sqliteFailure(StorageErrorCode code, sqlite3* db, const QString& context) {
    return StorageError{code, QString::fromUtf8(sqlite3_errmsg(db)), context};
}

QString columnText(sqlite3_stmt* statement, int column) {
    const unsigned char* text = sqlite3_column_text(statement, column);
    if (text == nullptr) {
        return {};
    }
    return QString::fromUtf8(reinterpret_cast<const char*>(text));
}

// Frees a one-shot statement on scope exit. Cached statements belong to StatementCache; these
// are the schema probes and pragma readbacks that live for one function call.
class StatementReleaser {
public:
    explicit StatementReleaser(sqlite3_stmt** slot) noexcept : slot_(slot) {}
    ~StatementReleaser() {
        if (*slot_ != nullptr) {
            sqlite3_finalize(*slot_);
        }
    }

    StatementReleaser(const StatementReleaser&) = delete;
    StatementReleaser& operator=(const StatementReleaser&) = delete;

private:
    sqlite3_stmt** slot_;
};

std::optional<StorageError> execScript(sqlite3* db, const char* sql) {
    char* message = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &message);
    if (rc == SQLITE_OK) {
        return std::nullopt;
    }
    const QString detail = message != nullptr ? QString::fromUtf8(message)
                                              : QString::fromUtf8(sqlite3_errmsg(db));
    sqlite3_free(message);
    return StorageError{StorageErrorCode::Pragma, detail, QString::fromLatin1(sql)};
}

std::optional<StorageError> readPragmaInt(sqlite3* db, const char* pragma, int* value) {
    sqlite3_stmt* statement = nullptr;
    StatementReleaser release(&statement);
    if (sqlite3_prepare_v2(db, pragma, -1, &statement, nullptr) != SQLITE_OK) {
        return sqliteFailure(StorageErrorCode::Pragma, db, QString::fromLatin1(pragma));
    }
    if (sqlite3_step(statement) != SQLITE_ROW) {
        return sqliteFailure(StorageErrorCode::Pragma, db, QString::fromLatin1(pragma));
    }
    *value = sqlite3_column_int(statement, 0);
    return std::nullopt;
}

std::optional<StorageError> readPragmaText(sqlite3* db, const char* pragma, QString* value) {
    sqlite3_stmt* statement = nullptr;
    StatementReleaser release(&statement);
    if (sqlite3_prepare_v2(db, pragma, -1, &statement, nullptr) != SQLITE_OK) {
        return sqliteFailure(StorageErrorCode::Pragma, db, QString::fromLatin1(pragma));
    }
    if (sqlite3_step(statement) != SQLITE_ROW) {
        return sqliteFailure(StorageErrorCode::Pragma, db, QString::fromLatin1(pragma));
    }
    *value = columnText(statement, 0);
    return std::nullopt;
}

std::optional<StorageError> expectInt(const char* pragma, int actual, int expected) {
    if (actual == expected) {
        return std::nullopt;
    }
    return StorageError{
        StorageErrorCode::Pragma,
        QStringLiteral("%1 read back as %2, expected %3")
            .arg(QString::fromLatin1(pragma))
            .arg(actual)
            .arg(expected),
        QStringLiteral("pragma readback")};
}

std::optional<StorageError> expectText(const char* pragma, const QString& actual,
                                       const QString& expected) {
    if (actual.compare(expected, Qt::CaseInsensitive) == 0) {
        return std::nullopt;
    }
    return StorageError{StorageErrorCode::Pragma,
                        QStringLiteral("%1 read back as '%2', expected '%3'")
                            .arg(QString::fromLatin1(pragma), actual, expected),
                        QStringLiteral("pragma readback")};
}

}  // namespace

Database::Database(sqlite3* handle, QString path)
    : handle_(handle),
      path_(std::move(path)),
      statements_(std::make_unique<StatementCache>(handle)) {}

Database::~Database() {
    // The destructor cannot report, so it skips the leak assertion close() makes. With a
    // statement still live sqlite3_close_v2() defers the close instead of corrupting the handle.
    if (handle_ == nullptr) {
        return;
    }
    statements_->finalizeAll();
    sqlite3_close_v2(handle_);
    handle_ = nullptr;
}

Database::Database(Database&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)),
      path_(std::move(other.path_)),
      statements_(std::move(other.statements_)) {}

Database& Database::operator=(Database&& other) noexcept {
    if (this != &other) {
        // Release our handle first: assigning over a live connection would leak it.
        if (handle_ != nullptr) {
            statements_->finalizeAll();
            sqlite3_close_v2(handle_);
        }
        handle_ = std::exchange(other.handle_, nullptr);
        path_ = std::move(other.path_);
        statements_ = std::move(other.statements_);
    }
    return *this;
}

std::optional<Database> Database::open(const QString& path, StorageError* error) {
    initStorageResources();

    // NOMUTEX is safe because the handle is confined to the storage thread.
    sqlite3* handle = nullptr;
    const QByteArray utf8Path = path.toUtf8();
    const int rc = sqlite3_open_v2(utf8Path.constData(), &handle,
                                   SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX,
                                   nullptr);
    if (rc != SQLITE_OK) {
        const QString context = QStringLiteral("open '%1'").arg(path);
        *error = handle != nullptr
                     ? sqliteFailure(StorageErrorCode::Open, handle, context)
                     : StorageError{StorageErrorCode::Open,
                                    QStringLiteral("sqlite3_open_v2 failed with code %1").arg(rc),
                                    context};
        sqlite3_close(handle);
        return std::nullopt;
    }

    Database database(handle, path);
    if (auto failure = database.applyPragmas()) {
        *error = *failure;
        return std::nullopt;
    }

    // FTS5 carries the security weight; a build without it cannot run Tide's search.
    if (sqlite3_compileoption_used("ENABLE_FTS5") != 1) {
        *error = StorageError{StorageErrorCode::Fts5Missing,
                              QStringLiteral("this SQLite build has no FTS5 (ENABLE_FTS5 != 1); "
                                             "Tide cannot open a database without it"),
                              QStringLiteral("sqlite_compileoption_used")};
        return std::nullopt;
    }
    if (!registerSearchRank(handle)) {
        *error = sqliteFailure(StorageErrorCode::Open, handle,
                               QStringLiteral("register the search ranking"));
        return std::nullopt;
    }

    return std::optional<Database>(std::move(database));
}

std::optional<Database> Database::openReadOnly(const QString& path, StorageError* error) {
    const QString context = QStringLiteral("open '%1' read-only").arg(path);
    // SQLite reports a missing file only as "unable to open database file".
    if (!QFileInfo(path).isFile()) {
        *error = StorageError{StorageErrorCode::Open, QStringLiteral("the file does not exist"),
                              context};
        return std::nullopt;
    }

    sqlite3* handle = nullptr;
    const QByteArray utf8Path = path.toUtf8();
    const int rc = sqlite3_open_v2(utf8Path.constData(), &handle,
                                   SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr);
    if (rc != SQLITE_OK) {
        *error = handle != nullptr
                     ? sqliteFailure(StorageErrorCode::Open, handle, context)
                     : StorageError{StorageErrorCode::Open,
                                    QStringLiteral("sqlite3_open_v2 failed with code %1").arg(rc),
                                    context};
        sqlite3_close(handle);
        return std::nullopt;
    }

    Database database(handle, path);
    // query_only also stops writes to attached and temporary databases.
    for (const char* assignment : {"PRAGMA busy_timeout = 5000;", "PRAGMA query_only = ON;",
                                   "PRAGMA temp_store = MEMORY;"}) {
        if (auto failure = execScript(handle, assignment)) {
            *error = *failure;
            return std::nullopt;
        }
    }

    int version = 0;
    if (auto failure = database.schemaVersion(&version)) {
        *error = *failure;
        return std::nullopt;
    }
    if (version > kMaxSupportedSchemaVersion) {
        *error = StorageError{StorageErrorCode::SchemaTooNew,
                              QStringLiteral("schema version %1 is newer than this build supports "
                                             "(%2); update Tide")
                                  .arg(version)
                                  .arg(kMaxSupportedSchemaVersion),
                              context};
        return std::nullopt;
    }
    if (version < kMaxSupportedSchemaVersion) {
        *error = StorageError{StorageErrorCode::Migration,
                              QStringLiteral("schema version %1 is older than this build expects "
                                             "(%2); open Tide once to update it")
                                  .arg(version)
                                  .arg(kMaxSupportedSchemaVersion),
                              context};
        return std::nullopt;
    }
    if (!registerSearchRank(handle)) {
        *error = sqliteFailure(StorageErrorCode::Open, handle,
                               QStringLiteral("register the search ranking"));
        return std::nullopt;
    }
    return std::optional<Database>(std::move(database));
}

sqlite3* Database::handle() const noexcept { return handle_; }

const QString& Database::path() const noexcept { return path_; }

int Database::statementCount() const noexcept {
    if (handle_ == nullptr) {
        return 0;
    }
    int count = 0;
    for (sqlite3_stmt* statement = sqlite3_next_stmt(handle_, nullptr); statement != nullptr;
         statement = sqlite3_next_stmt(handle_, statement)) {
        ++count;
    }
    return count;
}

std::optional<StorageError> Database::applyPragmas() {
    // auto_vacuum is latched by the first table, so a fresh file must set it before the
    // migration creates anything. It is still read back on a reopen: a file that ended up at 0
    // makes incremental_vacuum a permanent no-op.
    bool fresh = false;
    if (auto failure = isFreshDatabase(&fresh)) {
        return failure;
    }
    if (fresh) {
        if (auto failure = execScript(handle_, "PRAGMA auto_vacuum = INCREMENTAL;")) {
            return failure;
        }
    }

    // The connection pragma set. journal_mode is the odd one out: SQLite only switches to WAL
    // outside a transaction, which open() is.
    constexpr std::array<const char*, 8> kAssignments{
        "PRAGMA journal_mode = WAL;",
        "PRAGMA synchronous = NORMAL;",
        "PRAGMA busy_timeout = 5000;",
        "PRAGMA foreign_keys = ON;",
        "PRAGMA trusted_schema = ON;",
        "PRAGMA temp_store = MEMORY;",
        "PRAGMA cache_size = -32000;",
        "PRAGMA wal_autocheckpoint = 8192;",
    };
    for (const char* assignment : kAssignments) {
        if (auto failure = execScript(handle_, assignment)) {
            return failure;
        }
    }

    PragmaReport report;
    if (auto failure = readPragmas(&report)) {
        return failure;
    }
    // Assert the readback rather than trusting that a set took effect. This is the check that
    // catches auto_vacuum applied after DDL, or a WAL switch that was refused.
    const std::array<std::optional<StorageError>, 8> checks{
        expectText("PRAGMA journal_mode", report.journalMode, QStringLiteral("wal")),
        expectInt("PRAGMA synchronous", report.synchronous, 1),
        expectInt("PRAGMA busy_timeout", report.busyTimeout, 5000),
        expectInt("PRAGMA foreign_keys", report.foreignKeys, 1),
        expectInt("PRAGMA trusted_schema", report.trustedSchema, 1),
        expectInt("PRAGMA temp_store", report.tempStore, 2),
        expectInt("PRAGMA cache_size", report.cacheSize, -32000),
        // A file that got its first table before auto_vacuum was set reads back 0; the remedy
        // belongs in the message because the only fix is to rebuild the database.
        report.autoVacuum == 2
                ? std::nullopt
                : std::optional<StorageError>(StorageError{
                          StorageErrorCode::Pragma,
                          QStringLiteral("PRAGMA auto_vacuum read back as %1, expected 2 — this "
                                         "file predates auto_vacuum and must be deleted and "
                                         "re-synced")
                                  .arg(report.autoVacuum),
                          QStringLiteral("pragma readback")}),
    };
    for (const auto& check : checks) {
        if (check.has_value()) {
            return check;
        }
    }
    return std::nullopt;
}

std::optional<StorageError> Database::isFreshDatabase(bool* fresh) const {
    sqlite3_stmt* statement = nullptr;
    StatementReleaser release(&statement);
    if (sqlite3_prepare_v2(handle_, "SELECT count(*) FROM sqlite_master;", -1, &statement,
                           nullptr) != SQLITE_OK) {
        return sqliteFailure(StorageErrorCode::Open, handle_,
                             QStringLiteral("inspect sqlite_master"));
    }
    if (sqlite3_step(statement) != SQLITE_ROW) {
        return sqliteFailure(StorageErrorCode::Open, handle_,
                             QStringLiteral("inspect sqlite_master"));
    }
    *fresh = sqlite3_column_int(statement, 0) == 0;
    return std::nullopt;
}

std::optional<StorageError> Database::readPragmas(PragmaReport* report) const {
    if (handle_ == nullptr) {
        return StorageError{StorageErrorCode::Close, QStringLiteral("database is closed"),
                            QStringLiteral("read pragmas")};
    }
    if (auto failure = readPragmaText(handle_, "PRAGMA journal_mode;", &report->journalMode)) {
        return failure;
    }
    if (auto failure = readPragmaInt(handle_, "PRAGMA synchronous;", &report->synchronous)) {
        return failure;
    }
    if (auto failure = readPragmaInt(handle_, "PRAGMA busy_timeout;", &report->busyTimeout)) {
        return failure;
    }
    if (auto failure = readPragmaInt(handle_, "PRAGMA foreign_keys;", &report->foreignKeys)) {
        return failure;
    }
    if (auto failure = readPragmaInt(handle_, "PRAGMA trusted_schema;", &report->trustedSchema)) {
        return failure;
    }
    if (auto failure = readPragmaInt(handle_, "PRAGMA temp_store;", &report->tempStore)) {
        return failure;
    }
    if (auto failure = readPragmaInt(handle_, "PRAGMA cache_size;", &report->cacheSize)) {
        return failure;
    }
    return readPragmaInt(handle_, "PRAGMA auto_vacuum;", &report->autoVacuum);
}

std::optional<StorageError> Database::hasTable(const char* name, bool* present) const {
    sqlite3_stmt* statement = nullptr;
    StatementReleaser release(&statement);
    if (sqlite3_prepare_v2(handle_,
                           "SELECT count(*) FROM sqlite_master WHERE type = 'table' AND name = ?1;",
                           -1, &statement, nullptr) != SQLITE_OK) {
        return sqliteFailure(StorageErrorCode::Open, handle_,
                             QStringLiteral("inspect sqlite_master"));
    }
    if (sqlite3_bind_text(statement, 1, name, -1, SQLITE_STATIC) != SQLITE_OK) {
        return sqliteFailure(StorageErrorCode::Open, handle_,
                             QStringLiteral("inspect sqlite_master"));
    }
    if (sqlite3_step(statement) != SQLITE_ROW) {
        return sqliteFailure(StorageErrorCode::Open, handle_,
                             QStringLiteral("inspect sqlite_master"));
    }
    *present = sqlite3_column_int(statement, 0) == 1;
    return std::nullopt;
}

std::optional<StorageError> Database::schemaVersion(int* version) const {
    *version = 0;
    if (handle_ == nullptr) {
        return StorageError{StorageErrorCode::Close, QStringLiteral("database is closed"),
                            QStringLiteral("read schema_version")};
    }
    bool present = false;
    if (auto failure = hasTable("meta", &present)) {
        return failure;
    }
    // A fresh database has no meta table at all, which is version 0 rather than an error, and
    // meta without a version row is the same state (the row lands with 001).
    if (!present) {
        return std::nullopt;
    }

    sqlite3_stmt* statement = nullptr;
    StatementReleaser release(&statement);
    if (sqlite3_prepare_v2(handle_, "SELECT value FROM meta WHERE key = 'schema_version';", -1,
                           &statement, nullptr) != SQLITE_OK) {
        return sqliteFailure(StorageErrorCode::Migration, handle_,
                             QStringLiteral("read schema_version"));
    }
    const int rc = sqlite3_step(statement);
    if (rc == SQLITE_DONE) {
        return std::nullopt;
    }
    if (rc != SQLITE_ROW) {
        return sqliteFailure(StorageErrorCode::Migration, handle_,
                             QStringLiteral("read schema_version"));
    }
    const QString text = columnText(statement, 0);
    bool parsed = false;
    const int value = text.toInt(&parsed);
    if (!parsed) {
        return StorageError{StorageErrorCode::Migration,
                            QStringLiteral("meta.schema_version is not an integer: '%1'").arg(text),
                            QStringLiteral("read schema_version")};
    }
    *version = value;
    return std::nullopt;
}

std::optional<StorageError> Database::integrityCheck() {
    if (handle_ == nullptr) {
        return StorageError{StorageErrorCode::Close, QStringLiteral("database is closed"),
                            QStringLiteral("integrity check")};
    }

    if (auto failure = statements_->prepare(StmtId::IntegrityCheck, "PRAGMA integrity_check;")) {
        return failure;
    }
    {
        ScopedStmtReset statement(statements_->get(StmtId::IntegrityCheck));
        if (sqlite3_step(statement.get()) != SQLITE_ROW) {
            return sqliteFailure(StorageErrorCode::Integrity, handle_,
                                 QStringLiteral("PRAGMA integrity_check"));
        }
        // The first row is the verdict; PRAGMA integrity_check reports "ok" only when every
        // page check passed, and otherwise lists up to 100 problems.
        const QString verdict = columnText(statement.get(), 0);
        if (verdict != QStringLiteral("ok")) {
            return StorageError{StorageErrorCode::Integrity, verdict,
                                QStringLiteral("PRAGMA integrity_check")};
        }
    }

    // The FTS5 index is separate storage, so the page-level check above does not cover it.
    // Nothing to cross-check before article_fts exists.
    bool present = false;
    if (auto failure = hasTable("article_fts", &present)) {
        return failure;
    }
    if (!present) {
        return std::nullopt;
    }

    if (auto failure = statements_->prepare(StmtId::FtsIntegrityCheck,
                                            "INSERT INTO article_fts(article_fts) "
                                            "VALUES('integrity-check');")) {
        return failure;
    }
    ScopedStmtReset statement(statements_->get(StmtId::FtsIntegrityCheck));
    if (sqlite3_step(statement.get()) != SQLITE_DONE) {
        return sqliteFailure(StorageErrorCode::Integrity, handle_,
                             QStringLiteral("article_fts integrity-check"));
    }
    return std::nullopt;
}

std::optional<StorageError> Database::walCheckpoint(WalCheckpoint mode) {
    if (handle_ == nullptr) {
        return StorageError{StorageErrorCode::Close, QStringLiteral("database is closed"),
                            QStringLiteral("wal_checkpoint")};
    }
    const char* pragma = "";
    switch (mode) {
        case WalCheckpoint::Passive:
            pragma = "PRAGMA wal_checkpoint(PASSIVE);";
            break;
        case WalCheckpoint::Full:
            pragma = "PRAGMA wal_checkpoint(FULL);";
            break;
        case WalCheckpoint::Restart:
            pragma = "PRAGMA wal_checkpoint(RESTART);";
            break;
        case WalCheckpoint::Truncate:
            pragma = "PRAGMA wal_checkpoint(TRUNCATE);";
            break;
    }

    sqlite3_stmt* statement = nullptr;
    StatementReleaser release(&statement);
    if (sqlite3_prepare_v2(handle_, pragma, -1, &statement, nullptr) != SQLITE_OK) {
        return sqliteFailure(StorageErrorCode::Checkpoint, handle_,
                             QString::fromLatin1(pragma));
    }
    if (sqlite3_step(statement) != SQLITE_ROW) {
        return sqliteFailure(StorageErrorCode::Checkpoint, handle_,
                             QString::fromLatin1(pragma));
    }
    // Row shape: busy, log frame count, frames checkpointed.
    const int busy = sqlite3_column_int(statement, 0);
    const int frames = sqlite3_column_int(statement, 1);
    const int checkpointed = sqlite3_column_int(statement, 2);
    // A passive checkpoint is expected to stop early while another reader is active; a
    // truncating one is the shutdown path and must actually drain the log.
    if (busy != 0 && mode == WalCheckpoint::Truncate) {
        return StorageError{StorageErrorCode::Checkpoint,
                            QStringLiteral("checkpoint blocked: %1 of %2 frames copied")
                                .arg(checkpointed)
                                .arg(frames),
                            QString::fromLatin1(pragma)};
    }
    return std::nullopt;
}

std::optional<StorageError> Database::finalizeStatements() {
    if (handle_ == nullptr) {
        return StorageError{StorageErrorCode::Close, QStringLiteral("database is closed"),
                            QStringLiteral("finalize statements")};
    }
    statements_->finalizeAll();
    // The cache is the only owner of a statement that outlives one function call. The raw
    // sqlite3_next_stmt() count is not an ownership test: FTS5 keeps its shadow-table
    // statements prepared for the life of the connection and SQLite releases them itself during
    // close, so it stays above zero once a content table exists.
    return std::nullopt;
}

std::optional<StorageError> Database::close() {
    if (handle_ == nullptr) {
        return std::nullopt;  // Idempotent: the destructor, or an earlier close(), got here first.
    }

    // Statements are finalized before the handle goes away.
    if (auto failure = finalizeStatements()) {
        return failure;
    }
    if (sqlite3_close_v2(handle_) != SQLITE_OK) {
        return sqliteFailure(StorageErrorCode::Close, handle_, QStringLiteral("sqlite3_close_v2"));
    }
    handle_ = nullptr;
    return std::nullopt;
}

}  // namespace tide::storage
