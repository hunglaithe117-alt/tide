// Rebuilds the full-text index from the article table.
#pragma once

#include <optional>

#include "storage/database.h"

namespace tide::storage {

// Takes seconds on a large database, during which nothing else is read or written.
std::optional<StorageError> rebuildSearchIndex(Database& db);

}  // namespace tide::storage
