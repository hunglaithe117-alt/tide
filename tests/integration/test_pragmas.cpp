// Pragmas are applied and read back on every open, cached statements are released before the
// handle closes, and integrity checks pass. FTS5 is not asserted: Database::open() already
// refuses to run without it.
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

// Some pragma cases need the schema to exist.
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

    // auto_vacuum = 2 is INCREMENTAL; it can only be set before any table is created.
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

    // Reopening cannot set auto_vacuum; a file that lost it would make incremental_vacuum a
    // permanent no-op.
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
    // No migration here: FTS5 keeps its own statements prepared on the connection, which would
    // distort the count.
    CHECK(db->statementCount() == 0);

    // Without a schema the integrity check is a single cached statement; running it twice proves
    // it was reset properly.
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

        const auto integrity = db->integrityCheck();
        INFO(detail(integrity));
        CHECK(integrity == std::nullopt);

        // Shutdown drains the WAL before closing.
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
