#include "storage/migration_runner.h"

#include <QFile>

#include <vector>

// tide_storage is the only target allowed to include this (01 §2).
#include <sqlite3.h>

namespace tide::storage {
namespace {

// T1.3 correction 1 — the migration text is a compiled-in table. QFile on a ":" path reads the
// qrc bundle inside the binary, so there is nothing on disk to lose in a .app (01 §4.2).
QByteArray readResource(const char* path) {
    QFile file(QString::fromLatin1(path));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return file.readAll();
}

std::optional<StorageError> execScript(sqlite3* db, const QByteArray& sql,
                                       StorageErrorCode code, const QString& context) {
    char* message = nullptr;
    if (sqlite3_exec(db, sql.constData(), nullptr, nullptr, &message) == SQLITE_OK) {
        return std::nullopt;
    }
    const QString detail =
        message != nullptr ? QString::fromUtf8(message) : QString::fromUtf8(sqlite3_errmsg(db));
    sqlite3_free(message);
    return StorageError{code, detail, context};
}

// Ends the write transaction if one is still open (sqlite3_get_autocommit() is 0 exactly then).
// The return code is ignored: the caller is already reporting the failure that caused this, and
// a refused ROLLBACK leaves the connection in autocommit mode with nothing left to undo.
void rollbackIfOpen(sqlite3* db) {
    if (sqlite3_get_autocommit(db) == 0) {
        sqlite3_exec(db, "ROLLBACK;", nullptr, nullptr, nullptr);
    }
}

}  // namespace

std::span<const Migration> defaultMigrations() {
    // Built once per process. The table's construction registers the bundle itself, so a caller
    // that asks for the migrations before any Database::open() still reads the compiled-in SQL
    // instead of freezing an empty QByteArray for the rest of the process. The order here is the
    // apply order; run() rejects anything out of sequence.
    static const std::vector<Migration> table = [] {
        initStorageResources();
        return std::vector<Migration>{
            Migration{1, "001_init", readResource(":/migrations/001_init.sql")},
        };
    }();
    return table;
}

MigrationRunner::MigrationRunner(std::span<const Migration> migrations)
    : migrations_(migrations) {}

std::optional<StorageError> MigrationRunner::run(Database& db) const {
    if (migrations_.empty()) {
        return StorageError{StorageErrorCode::MigrationTable,
                            QStringLiteral("no migrations are compiled into this binary"),
                            QStringLiteral("migration table")};
    }

    // Validate before touching the database: a duplicate or unsorted version would apply
    // migrations in an order nobody tested.
    for (std::size_t index = 0; index < migrations_.size(); ++index) {
        const Migration& migration = migrations_[index];
        const QString name = migration.name != nullptr ? QString::fromLatin1(migration.name)
                                                       : QStringLiteral("<unnamed>");
        if (migration.version <= 0 || migration.name == nullptr) {
            return StorageError{StorageErrorCode::MigrationTable,
                                QStringLiteral("migration %1 (%2) has no positive version or no "
                                               "name")
                                    .arg(migration.version)
                                    .arg(name),
                                QStringLiteral("migration table")};
        }
        if (index > 0 && migration.version <= migrations_[index - 1].version) {
            return StorageError{StorageErrorCode::MigrationTable,
                                QStringLiteral("migration %1 (%2) is not after version %3")
                                    .arg(migration.version)
                                    .arg(name)
                                    .arg(migrations_[index - 1].version),
                                QStringLiteral("migration table")};
        }
        if (migration.sql.isEmpty()) {
            return StorageError{StorageErrorCode::ResourceMissing,
                                QStringLiteral("migration %1 (%2) has no SQL; :/migrations is not "
                                               "linked into this binary")
                                    .arg(migration.version)
                                    .arg(name),
                                QStringLiteral("migration table")};
        }
    }

    int current = 0;
    if (auto failure = db.schemaVersion(&current)) {
        return failure;
    }

    // 02 §3.2 — a database written by a newer build is refused, not migrated down: the older
    // code would silently drop what the newer schema relies on.
    if (current > kMaxSupportedSchemaVersion) {
        return StorageError{StorageErrorCode::SchemaTooNew,
                            QStringLiteral("database schema_version is %1 but this build supports "
                                           "at most %2; the database was written by a newer Tide, "
                                           "so upgrade the app instead of downgrading the database")
                                .arg(current)
                                .arg(kMaxSupportedSchemaVersion),
                            QStringLiteral("open")};
    }

    // A current database is a no-op with no write lock: reopening must not touch the WAL.
    for (const Migration& migration : migrations_) {
        if (migration.version <= current) {
            continue;
        }
        if (auto failure = applyOne(db, migration)) {
            return failure;
        }
        current = migration.version;
    }
    return std::nullopt;
}

std::optional<StorageError> MigrationRunner::applyOne(Database& db,
                                                      const Migration& migration) const {
    sqlite3* handle = db.handle();
    const QString context = QStringLiteral("migration %1 (%2)")
                                .arg(migration.version)
                                .arg(QString::fromLatin1(migration.name));

    if (auto failure =
            execScript(handle, "BEGIN IMMEDIATE;", StorageErrorCode::Migration, context)) {
        return failure;
    }

    // T1.3 correction 3 — re-read the version inside the write lock. Two openers that both read
    // 0 before the lock would otherwise both run 001; the second one now sees the first one's
    // commit and does nothing.
    int locked = 0;
    if (auto failure = db.schemaVersion(&locked)) {
        rollbackIfOpen(handle);
        return failure;
    }
    if (locked >= migration.version) {
        return execScript(handle, "COMMIT;", StorageErrorCode::Migration, context);
    }

    if (auto failure =
            execScript(handle, migration.sql, StorageErrorCode::Migration, context)) {
        rollbackIfOpen(handle);
        return failure;
    }

    // 02 §3.2 step 3 — the runner owns the version row, so no migration file can forget it.
    const QByteArray versionRow =
        QStringLiteral("INSERT OR REPLACE INTO meta (key, value) VALUES ('schema_version', '%1');")
            .arg(migration.version)
            .toUtf8();
    if (auto failure =
            execScript(handle, versionRow, StorageErrorCode::Migration, context)) {
        rollbackIfOpen(handle);
        return failure;
    }

    if (auto failure = execScript(handle, "COMMIT;", StorageErrorCode::Migration, context)) {
        // A COMMIT that is refused (SQLITE_BUSY on a deferred writer, for instance) leaves the
        // transaction open, so the rollback has to happen here.
        rollbackIfOpen(handle);
        return failure;
    }
    return std::nullopt;
}

}  // namespace tide::storage
