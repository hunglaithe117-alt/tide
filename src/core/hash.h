// Cross-feed duplicate detection: the content hash stored in article.hash (02 §2.2).
#pragma once

#include <QString>

namespace tide::core {

// Returns the 64-character lowercase SHA-256 hex digest of the normalised title and the
// normalised 512-character body prefix, joined by a newline.
//
// The normalisation is what makes syndicated copies of one post (different feeds, different
// markup, different Unicode normal form) produce the same hash; it is deliberately lossy, so
// the hash is only ever a grouping key and never a content substitute.
QString articleDuplicateHash(const QString& title, const QString& plainText);

}  // namespace tide::core
