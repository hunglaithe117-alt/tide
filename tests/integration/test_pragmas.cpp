// 02 §3.1 / 01 §3.3 — the pragma set is applied and read back on every open, the statement
// table is emptied before the handle closes, and both integrity checks pass (T1.3 corrections
// 2, 5 and 6).
//
// FTS5 presence is not asserted here: Database::open() refuses to return a handle without
// ENABLE_FTS5, so every case in this file would fail first.
#include <catch2/catch_test_macros.hpp>

#include <QTemporaryDir>

#include <optional>
#include <string>

#include "storage/database.h"
#include "storage/migration_runner.h"

using tide::storage::Database;
using tide::storage::MigrationRunner;
using tide::storage::PragmaReport;
using tide::storage::StorageError;
using tide::storage::WalCheckpoint;

namespace {

constexpr const char* kTideDbName = "tide.db";

std::string detail(const std::optional<StorageError>& error) {
    return error.has_value() ? error->message.toStdString() : std::string{"<no error>"};
}

PragmaReport readPragmasOf(Database& db) {
    PragmaReport report;
    const auto failure = db.readPragmas(&report);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    return report;
}

// Opens and migrates: the pragma cases that read the schema need the frozen v1 to exist.
void migrate(Database& db) {
    const auto failure = MigrationRunner(tide::storage::defaultMigrations()).run(db);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
}

}  // namespace

TEST_CASE("test_pragmas_fresh_database_reads_back_the_spec_set", "[pragmas]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageError error;
    auto db = Database::open(dir.filePath(QLatin1String(kTideDbName)), &error);
    REQUIRE(db.has_value());

    // 02 §3.1.2 values plus auto_vacuum = 2 (INCREMENTAL), which 02 §3.1.1 sets before any DDL.
    const PragmaReport report = readPragmasOf(*db);
    CHECK(report.journalMode.compare(QStringLiteral("wal"), Qt::CaseInsensitive) == 0);
    CHECK(report.synchronous == 1);
    CHECK(report.busyTimeout == 5000);
    CHECK(report.foreignKeys == 1);
    CHECK(report.trustedSchema == 1);
    CHECK(report.tempStore == 2);
    CHECK(report.cacheSize == -32000);
    CHECK(report.autoVacuum == 2);
}

TEST_CASE("test_pragmas_reopen_keeps_incremental_auto_vacuum", "[pragmas]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QLatin1String(kTideDbName));
    StorageError error;
    {
        auto db = Database::open(path, &error);
        REQUIRE(db.has_value());
        migrate(*db);
        REQUIRE(db->close() == std::nullopt);
    }

    // The reopen takes the "existing file" path, which cannot set auto_vacuum any more; a file
    // that lost it would make incremental_vacuum (02 §6.3) a permanent no-op (T1.3 correction 6).
    auto reopened = Database::open(path, &error);
    REQUIRE(reopened.has_value());
    const PragmaReport report = readPragmasOf(*reopened);
    CHECK(report.autoVacuum == 2);
    CHECK(report.journalMode.compare(QStringLiteral("wal"), Qt::CaseInsensitive) == 0);
    CHECK(report.foreignKeys == 1);
    CHECK(report.trustedSchema == 1);
}

TEST_CASE("test_pragmas_cached_statements_are_finalized_before_close", "[pragmas]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageError error;
    auto db = Database::open(dir.filePath(QLatin1String(kTideDbName)), &error);
    REQUIRE(db.has_value());
    // No migration in this case: FTS5 keeps its own shadow-table statements prepared on the
    // connection, so the count would no longer isolate the cache (see statementCount()).
    CHECK(db->statementCount() == 0);

    // The integrity check of a schema-less database is the page-level PRAGMA on its own, which
    // is one cached statement; running it twice proves the ScopedStmtReset guard left it usable.
    const auto first = db->integrityCheck();
    INFO(detail(first));
    CHECK(first == std::nullopt);
    const auto second = db->integrityCheck();
    INFO(detail(second));
    CHECK(second == std::nullopt);
    CHECK(db->statementCount() == 1);

    const auto finalized = db->finalizeStatements();
    INFO(detail(finalized));
    REQUIRE(finalized == std::nullopt);
    CHECK(db->statementCount() == 0);

    // close() is only allowed once the statement table is empty (T1.3 correction 5).
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_pragmas_integrity_checks_and_checkpoint_survive_reopen", "[pragmas]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QLatin1String(kTideDbName));
    StorageError error;
    {
        auto db = Database::open(path, &error);
        REQUIRE(db.has_value());
        migrate(*db);

        // 02 §6.3 step 1 — page-level integrity, then the FTS5 external-content cross-check.
        const auto integrity = db->integrityCheck();
        INFO(detail(integrity));
        CHECK(integrity == std::nullopt);

        // 02 §4.1 — the shutdown checkpoint drains the WAL before the handle goes away.
        const auto checkpoint = db->walCheckpoint(WalCheckpoint::Truncate);
        INFO(detail(checkpoint));
        CHECK(checkpoint == std::nullopt);
        REQUIRE(db->close() == std::nullopt);
    }

    auto reopened = Database::open(path, &error);
    REQUIRE(reopened.has_value());
    const auto integrity = reopened->integrityCheck();
    INFO(detail(integrity));
    CHECK(integrity == std::nullopt);
    CHECK(reopened->close() == std::nullopt);
}
