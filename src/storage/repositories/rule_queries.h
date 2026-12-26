// Article reads for the rules screens: a sample to try a rule on, and what rules have hidden.
#pragma once

#include <QVector>

#include <optional>

#include "core/types.h"
#include "storage/database.h"

namespace tide::storage {

// The newest articles in a feed, a folder with everything below it, or anywhere (Scope::Kind::All).
// Hidden ones are included, because a rule that hides is judged by what it already hid.
std::optional<StorageError> newestArticleIds(Database& db, const tide::Scope& scope, int limit,
                                             QVector<qint64>* out);

// Newest first. Hidden articles appear in no other list.
std::optional<StorageError> hiddenArticles(Database& db, int limit,
                                           QVector<tide::ArticleListItem>* out);

}  // namespace tide::storage
