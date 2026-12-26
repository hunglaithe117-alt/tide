// Startup probe behind the `--smoke` contract.
//
// Opens the database under `dataDir` with Database::open() and applies every compiled-in migration.
// The contract it serves — one JSON line, exit 0 — is permanent.
#pragma once

#include <QString>

namespace tide::storage {

struct SmokeProbeResult {
    QString dbPath;         // Absolute path of the database that was opened.
    QString schemaVersion;  // meta.schema_version after the migration.
    QString error;          // Empty on success; a user-facing diagnostic otherwise.
};

SmokeProbeResult runSmokeProbe(const QString& dataDir);

}  // namespace tide::storage
