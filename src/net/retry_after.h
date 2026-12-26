// Parsing of the Retry-After response header.
#pragma once

#include <QByteArray>

#include <optional>

namespace tide::net {

// Seconds to wait, from either form RFC 9110 allows: delta seconds or an HTTP date. A date in the
// past gives 0. Returns nullopt for a missing or malformed value. The value is not clamped.
std::optional<qint64> parseRetryAfter(const QByteArray& header, qint64 nowEpochSeconds);

}  // namespace tide::net
