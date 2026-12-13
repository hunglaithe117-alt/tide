// The `setting` table (05 §7.2).
//
// The repository stores and returns the persisted text form; interpreting that text as a typed
// value belongs to SettingsStore, which owns the schema. Keeping the split here means a second
// reader of the same table (a future CLI, the backup verifier) reads the same encoding.
#pragma once

#include <QHash>
#include <QString>

#include <optional>

#include "storage/database.h"

namespace tide::storage {

class SettingRepository {
public:
    explicit SettingRepository(Database& db);

    // Every persisted key and its raw stored text, in key order.
    std::optional<StorageError> loadAll(QHash<QString, QString>* out);

    // False with no error when the key has no row.
    std::optional<StorageError> get(const QString& key, QString* out, bool* found);

    // INSERT ... ON CONFLICT(key) DO UPDATE: one row per key, never a second.
    std::optional<StorageError> set(const QString& key, const QString& value);

    std::optional<StorageError> remove(const QString& key);

private:
    Database& db_;
};

}  // namespace tide::storage
