// Migrations on a fresh, current, failing and newer database file. The runner takes a span so
// a broken migration can be injected to test rollback.
#include <catch2/catch_test_macros.hpp>

#include <QFile>
#include <QSpan>
#include <QTemporaryDir>

#include <array>
#include <optional>
#include <string>

#include "storage/database.h"
#include "storage/migration_runner.h"

using tide::storage::Database;
using tide::storage::Migration;
using tide::storage::MigrationRunner;
using tide::storage::StorageError;
using tide::storage::StorageErrorCode;

namespace {

constexpr const char* kTideDbName = "tide.db";

// A minimal stand-in for 001 when a case needs a second migration after it.
constexpr const char* kMinimalV1 =
    "CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);"
    "CREATE TABLE probe (id INTEGER PRIMARY KEY, note TEXT NOT NULL);";

// Also creates `later`, so a following attempt to create it proves the failed one rolled back.
constexpr const char* kCorruptV2 =
    "CREATE TABLE later (id INTEGER PRIMARY KEY);"
    "INSERT INTO does_not_exist (id) VALUES (1);";

constexpr const char* kFixedV2 = "CREATE TABLE later (id INTEGER PRIMARY KEY);";

std::string detail(const std::optional<StorageError>& error) {
    return error.has_value() ? error->message.toStdString() : std::string{"<no error>"};
}

int schemaVersionOf(Database& db) {
    int version = -1;
    const auto failure = db.schemaVersion(&version);
    INFO(detail(failure));
    REQUIRE(failure == std::nullopt);
    return version;
}

}  // namespace

// Deliberately runs during static initialization, when the static library's qrc initializer
// has not run yet.
const QSpan<const tide::storage::Migration> kStartupMigrations =
        tide::storage::defaultMigrations();

TEST_CASE("test_migration_table_is_usable_before_any_database_open", "[migration]") {
    // A table built from an unregistered :/migrations resource freezes empty SQL for the rest of
    // the process, which only shows up as a migration failure much later.
    REQUIRE(kStartupMigrations.size() == 5);
    CHECK(kStartupMigrations.front().version == 1);
    CHECK_FALSE(kStartupMigrations.front().sql.isEmpty());
    CHECK(kStartupMigrations.front().sql.contains("CREATE TABLE"));
}

TEST_CASE("test_migration_compiled_in_table_matches_the_bundle", "[migration]") {
    // A test binary also consumes tide_storage as a static library, so reading the resource fails
    // unless it is explicitly initialised.
    tide::storage::initStorageResources();

    QFile resource(QStringLiteral(":/migrations/001_init.sql"));
    REQUIRE(resource.open(QIODevice::ReadOnly));

    const auto table = tide::storage::defaultMigrations();
    REQUIRE(table.size() == 5);
    CHECK(table.front().version == 1);
    CHECK(table.back().version == tide::storage::kMaxSupportedSchemaVersion);
    CHECK(table.front().sql == resource.readAll());
}

TEST_CASE("test_migration_fresh_database_migrates_to_the_newest_version", "[migration]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageError error;
    auto db = Database::open(dir.filePath(QLatin1String(kTideDbName)), &error);
    REQUIRE(db.has_value());

    const auto migrated = MigrationRunner(tide::storage::defaultMigrations()).run(*db);
    INFO(detail(migrated));
    REQUIRE(migrated == std::nullopt);

    CHECK(schemaVersionOf(*db) == tide::storage::kMaxSupportedSchemaVersion);
    // The schema, FTS5 triggers included, must pass its own integrity checks.
    const auto integrity = db->integrityCheck();
    INFO(detail(integrity));
    CHECK(integrity == std::nullopt);
    CHECK(db->close() == std::nullopt);
}

TEST_CASE("test_migration_second_open_does_not_rerun_the_migration", "[migration]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QLatin1String(kTideDbName));
    StorageError error;
    {
        auto db = Database::open(path, &error);
        REQUIRE(db.has_value());
        REQUIRE(MigrationRunner(tide::storage::defaultMigrations()).run(*db) == std::nullopt);
        REQUIRE(db->close() == std::nullopt);
    }

    auto reopened = Database::open(path, &error);
    REQUIRE(reopened.has_value());

    // Running cleanly proves the version check skips an applied migration.
    const std::array<Migration, 1> rerun{
        Migration{1, "001_init", "CREATE TABLE meta (key TEXT PRIMARY KEY);"}};
    const auto repeated = MigrationRunner(rerun).run(*reopened);
    INFO(detail(repeated));
    CHECK(repeated == std::nullopt);
    CHECK(schemaVersionOf(*reopened) == tide::storage::kMaxSupportedSchemaVersion);
}

TEST_CASE("test_migration_corrupt_migration_rolls_back_to_previous_version", "[migration]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageError error;
    auto db = Database::open(dir.filePath(QLatin1String(kTideDbName)), &error);
    REQUIRE(db.has_value());

    const std::array<Migration, 2> table{
        Migration{1, "001_probe", kMinimalV1},
        Migration{2, "002_corrupt", kCorruptV2},
    };
    const auto failed = MigrationRunner(table).run(*db);
    REQUIRE(failed.has_value());
    CHECK(failed->code == StorageErrorCode::Migration);
    CHECK(failed->context.contains(QStringLiteral("002_corrupt")));

    // Atomicity is per migration: 001 stays applied, 002 leaves nothing.
    CHECK(schemaVersionOf(*db) == 1);
    CHECK(db->integrityCheck() == std::nullopt);

    // Recreating `later` succeeds only if the failed migration was really rolled back.
    const std::array<Migration, 1> fixed{Migration{2, "002_fixed", kFixedV2}};
    const auto retried = MigrationRunner(fixed).run(*db);
    INFO(detail(retried));
    REQUIRE(retried == std::nullopt);
    CHECK(schemaVersionOf(*db) == 2);
}

TEST_CASE("test_migration_repairs_a_database_that_applied_the_first_003", "[migration]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QLatin1String(kTideDbName));
    StorageError error;
    {
        auto db = Database::open(path, &error);
        REQUIRE(db.has_value());
        const auto shipped = tide::storage::defaultMigrations();
        // What 003 held before it was edited.
        const std::array<Migration, 3> old{
                shipped[0], shipped[1],
                Migration{3, "003_first",
                          "CREATE INDEX idx_article_hidden ON article (id) WHERE is_hidden = 1;"
                          "CREATE INDEX idx_article_page_feed ON article (feed_id);"}};
        REQUIRE(MigrationRunner(old).run(*db) == std::nullopt);
        REQUIRE(db->close() == std::nullopt);
    }

    auto db = tide::storage::openMigrated(path, &error);
    INFO(detail(error));
    REQUIRE(db.has_value());
    CHECK(schemaVersionOf(*db) == tide::storage::kMaxSupportedSchemaVersion);
    // The list queries name these two, so preparing against them fails when one is missing.
    for (const char* index : {"idx_article_page_cover", "idx_article_feed_cover"}) {
        QString plan;
        const auto failure = db->explain(
                QStringLiteral("SELECT id FROM article INDEXED BY %1 WHERE is_hidden = 0")
                        .arg(QLatin1String(index)),
                {}, &plan);
        INFO(index << ": " << detail(failure));
        CHECK(failure == std::nullopt);
    }
}

TEST_CASE("test_migration_newer_schema_is_refused_with_downgrade_message", "[migration]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QLatin1String(kTideDbName));
    StorageError error;
    {
        auto db = Database::open(path, &error);
        REQUIRE(db.has_value());
        // This build must refuse to write to (or downgrade) a database from a newer one.
        const std::array<Migration, 2> future{
            Migration{1, "001_probe", kMinimalV1},
            Migration{99, "099_future", "CREATE TABLE future (id INTEGER PRIMARY KEY);"},
        };
        REQUIRE(MigrationRunner(future).run(*db) == std::nullopt);
        REQUIRE(db->close() == std::nullopt);
    }

    auto reopened = Database::open(path, &error);
    REQUIRE(reopened.has_value());
    const auto refused = MigrationRunner(tide::storage::defaultMigrations()).run(*reopened);
    REQUIRE(refused.has_value());
    CHECK(refused->code == StorageErrorCode::SchemaTooNew);
    CHECK(refused->message.contains(QStringLiteral("99")));
    CHECK(refused->message.contains(QStringLiteral("newer")));
    CHECK(refused->message.contains(QStringLiteral("downgrad")));
}
