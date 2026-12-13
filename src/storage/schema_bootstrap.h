// Startup probe behind the `--smoke` contract (01 §3.3, §4.2).
//
// Opens a throwaway database under `dataDir`, applies the v1 migration inside one immediate
// transaction, and asserts the three startup invariants (FTS5 compiled in, foreign_keys,
// trusted_schema). T1.3 replaces it with Database::open() + MigrationRunner; the contract it
// serves — one JSON line, exit 0 — is permanent.
#pragma once

#include <QByteArray>
#include <QString>

namespace tide::storage {

struct SmokeProbeResult {
    QString dbPath;         // Absolute path of the database that was opened.
    QString schemaVersion;  // meta.schema_version after the migration.
    QString error;          // Empty on success; a user-facing diagnostic otherwise.
};

SmokeProbeResult runSmokeProbe(const QString& dataDir, const QByteArray& initSql);

}  // namespace tide::storage
