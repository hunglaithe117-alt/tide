// Atomic schema migration protocol.
//
// The migration list is a table compiled into the binary, taking a lightweight MigrationView so
// tests can inject a deliberately broken migration over the same code path while staying
// compatible with Qt 6.4+. Each due migration is one BEGIN IMMEDIATE .. COMMIT, so the atomicity
// unit is the migration, not the run: a failure rolls that migration back and leaves the database
// at the last applied version.
#pragma once

#include <QByteArray>

#include <cstddef>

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

// Lightweight non-owning view over contiguous Migration entries (avoids Qt 6.7's QSpan).
class MigrationView {
public:
    constexpr MigrationView() = default;
    constexpr MigrationView(const Migration* data, std::size_t count) : data_(data), count_(count) {}
    template <typename Container>
    constexpr MigrationView(const Container& c) : data_(c.data()), count_(c.size()) {}

    constexpr const Migration* begin() const { return data_; }
    constexpr const Migration* end() const { return data_ + count_; }
    constexpr const Migration* data() const { return data_; }
    constexpr std::size_t size() const { return count_; }
    constexpr bool empty() const { return count_ == 0; }
    constexpr const Migration& operator[](std::size_t index) const { return data_[index]; }
    constexpr const Migration& front() const { return data_[0]; }
    constexpr const Migration& back() const { return data_[count_ - 1]; }

private:
    const Migration* data_ = nullptr;
    std::size_t count_ = 0;
};

// The newest schema this build understands. A file above it is refused with a downgrade
// message, never migrated down.
inline constexpr int kMaxSupportedSchemaVersion = 5;

// The migrations compiled into this binary, ascending. Empty when :/migrations is not linked
// (a static library's resource needs the anchor in storage_resources.cpp).
//
// Add new migrations here, in ascending order. The runner validates ordering and rejects
// duplicates before it touches a database.
MigrationView defaultMigrations();

class MigrationRunner {
public:
    explicit MigrationRunner(MigrationView migrations);

    // Applies every migration above the stored version. A database that is already current
    // takes no write lock at all. On failure the database is left at the last applied version
    // and the error names the migration that failed.
    std::optional<StorageError> run(Database& db) const;

private:
    std::optional<StorageError> applyOne(Database& db, const Migration& migration) const;

    MigrationView migrations_;
};

// Opens (or creates) the database at `path` and brings it to the newest schema. Run this before
// StorageEngine::start(), which does not migrate.
std::optional<Database> openMigrated(const QString& path, StorageError* error);

}  // namespace tide::storage
