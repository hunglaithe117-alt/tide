// Startup probe behind the `--smoke` contract.
//
// A thin wrapper over Database::open() and MigrationRunner: the pragma set and the migration
// sequence have exactly one implementation, in database.cpp and migration_runner.cpp. The
// contract this file serves — one JSON line, exit 0 — is permanent.
#include "storage/schema_bootstrap.h"

#include <QDir>

#include <optional>

#include "storage/database.h"
#include "storage/migration_runner.h"

namespace tide::storage {

SmokeProbeResult runSmokeProbe(const QString& dataDir) {
    SmokeProbeResult result;
    if (!QDir().mkpath(dataDir)) {
        result.error = QStringLiteral("cannot create data directory '%1'").arg(dataDir);
        return result;
    }
    result.dbPath = QDir(dataDir).filePath(QStringLiteral("tide.db"));

    StorageError error;
    std::optional<Database> database = openMigrated(result.dbPath, &error);
    if (!database.has_value()) {
        result.error = QStringLiteral("%1: %2").arg(error.context, error.message);
        return result;
    }

    int version = 0;
    if (auto failure = database->schemaVersion(&version)) {
        result.error = QStringLiteral("%1: %2").arg(failure->context, failure->message);
        return result;
    }
    result.schemaVersion = QString::number(version);

    if (auto failure = database->close()) {
        result.error = QStringLiteral("%1: %2").arg(failure->context, failure->message);
        return result;
    }
    return result;
}

}  // namespace tide::storage
