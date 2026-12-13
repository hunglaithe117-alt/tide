#include "storage/repositories/setting_repository.h"

#include "storage/repositories/statement.h"

namespace tide::storage {

SettingRepository::SettingRepository(Database& db) : db_(db) {}

std::optional<StorageError> SettingRepository::loadAll(QHash<QString, QString>* out) {
    Statement statement(db_, "SELECT key, value FROM setting ORDER BY key", "setting loadAll");
    if (auto failure = statement.failure()) {
        return failure;
    }
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) {
            return failure;
        }
        if (!row) {
            break;
        }
        out->insert(statement.text(0), statement.text(1));
    }
    return std::nullopt;
}

std::optional<StorageError> SettingRepository::get(const QString& key, QString* out,
                                                   bool* found) {
    Statement statement(db_, "SELECT value FROM setting WHERE key = ?1", "setting get");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, key)) {
        return failure;
    }
    bool row = false;
    if (auto failure = statement.step(&row)) {
        return failure;
    }
    *found = row;
    if (row) {
        *out = statement.text(0);
    }
    return std::nullopt;
}

std::optional<StorageError> SettingRepository::set(const QString& key, const QString& value) {
    Statement statement(db_,
                        "INSERT INTO setting (key, value) VALUES (?1, ?2) "
                        "ON CONFLICT(key) DO UPDATE SET value = excluded.value",
                        "setting set");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, key)) {
        return failure;
    }
    if (auto failure = statement.bind(2, value)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> SettingRepository::remove(const QString& key) {
    Statement statement(db_, "DELETE FROM setting WHERE key = ?1", "setting remove");
    if (auto failure = statement.failure()) {
        return failure;
    }
    if (auto failure = statement.bind(1, key)) {
        return failure;
    }
    bool row = false;
    return statement.step(&row);
}

}  // namespace tide::storage
