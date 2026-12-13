// Feed identity: the canonical form of a subscription URL (02 §2.1).
#pragma once

#include <QString>

namespace tide::core {

// Returns the canonical `feed.url_key` for `rawUrl`, applying the eight normalisation steps
// of 02 §2.1. The result is the UNIQUE identity of a subscription and the input to the
// fallback GUID hash (04 §1.4), so it must be stable across runs and platforms.
//
// Returns an empty string when `rawUrl` is not an absolute http/https URL with a host: such a
// URL cannot become a subscription, and the caller rejects it rather than storing a key that
// would collide with every other rejected feed.
QString canonicalUrlKey(const QString& rawUrl);

}  // namespace tide::core
