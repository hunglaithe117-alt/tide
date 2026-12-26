// Canonical form of a subscription URL, used as the feed's identity.
#pragma once

#include <QString>

namespace tide::core {

// Returns the canonical `feed.url_key` for `rawUrl`. The result is the UNIQUE identity of a
// subscription and an input to the fallback GUID hash, so it must be stable across runs and
// platforms.
//
// Returns an empty string when `rawUrl` is not an absolute http/https URL with a host; the caller
// must reject such a URL.
QString canonicalUrlKey(const QString& rawUrl);

}  // namespace tide::core
