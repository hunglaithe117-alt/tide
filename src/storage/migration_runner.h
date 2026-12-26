// Atomic schema migration protocol.
//
// The migration list is a table compiled into the binary, taking a QSpan so a test can inject
// a deliberately broken migration over the same code path. Each due migration is one
// BEGIN IMMEDIATE .. COMMIT, so the atomicity unit is the migration, not the run: a failure
// rolls that migration back and leaves the database at the last applied version.
#pragma once

#include <QByteArray>
#include <QSpan>

#include "storage/database.h"

namespace tide::storage {

// One migration. `sql` is the text of resources/migrations/NNN_*.sql as delivered by the Qt
// resource system, which is compiled into the binary rather than read from an adjacent file.
// Migration files must not carry connection pragmas.
struct Migration {
    int version = 0;
    const char* name = nullptr;
    QByteArray sql;
};

// The newest schema this build understands. A file above it is refused with a downgrade
// message, never migrated down.
inline constexpr int kMaxSupportedSchemaVersion = 5;

// The migrations compiled into this binary, ascending. Empty when :/migrations is not linked
// (a static library's resource needs the anchor in storage_resources.cpp).
//
// Add new migrations here, in ascending order. The runner validates ordering and rejects
// duplicates before it touches a database.
QSpan<const Migration> defaultMigrations();

class MigrationRunner {
public:
    explicit MigrationRunner(QSpan<const Migration> migrations);

    // Applies every migration above the stored version. A database that is already current
    // takes no write lock at all. On failure the database is left at the last applied version
    // and the error names the migration that failed.
    std::optional<StorageError> run(Database& db) const;

private:
    std::optional<StorageError> applyOne(Database& db, const Migration& migration) const;

    QSpan<const Migration> migrations_;
};

// Opens (or creates) the database at `path` and brings it to the newest schema. Run this before
// StorageEngine::start(), which does not migrate.
std::optional<Database> openMigrated(const QString& path, StorageError* error);

}  // namespace tide::storage
