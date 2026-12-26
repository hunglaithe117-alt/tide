// Request and result types of the HTTP layer.
#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>
#include <QUrl>

#include <memory>
#include <optional>

#include "core/types.h"

namespace tide::net {

// Interactive work must never wait behind background polling, so each lane has its own slots.
enum class FetchLane { Interactive, Background };

// Per-purpose body caps. They are per-request arguments; these are the defaults callers use.
inline constexpr qint64 kFeedMaxBytes = 10LL * 1024 * 1024;
inline constexpr qint64 kDiscoveryMaxBytes = 2LL * 1024 * 1024;
inline constexpr qint64 kImageMaxBytes = 5LL * 1024 * 1024;
inline constexpr qint64 kArticleMaxBytes = 5LL * 1024 * 1024;
inline constexpr qint64 kFaviconMaxBytes = 256LL * 1024;

struct FetchRequest {
    qint64 requestId = 0;  // 0 => assigned by HttpFetcher::fetch().
    FetchLane lane = FetchLane::Background;
    FetchKind kind = FetchKind::Feed;  // Decides the redirect and address policy.
    QUrl url;
    QByteArray method = "GET";  // GET | POST | HEAD
    QString etag;               // Sent as If-None-Match.
    QString lastModified;       // Sent as If-Modified-Since.
    QString acceptHeader;
    QByteArray postBody;
    // Dropped entirely when a redirect leaves the origin: they can carry credentials.
    QList<QPair<QByteArray, QByteArray>> extraHeaders;
    qint64 maxBytes = kFeedMaxBytes;
    int hardTimeoutMs = 30'000;
    int maxRedirects = 5;
    // Lets a user-configured Ai or Outbox endpoint live on this machine or the LAN. Any other kind
    // that sets it is a call-site bug and is refused.
    bool allowLocalhost = false;
};

enum class FetchStatus {
    Ok,           // 2xx
    NotModified,  // 304
    HttpError,    // Any other final status.
    NetworkError,
    Timeout,
    TooLarge,
    TooManyRedirects,
    BlockedUrl,
    Canceled
};

const char* fetchStatusName(FetchStatus status) noexcept;

struct FetchResult {
    qint64 requestId = 0;
    FetchStatus status = FetchStatus::NetworkError;
    int httpStatus = 0;
    QUrl requestedUrl;
    QUrl finalUrl;                   // After redirects.
    bool permanentRedirect = false;  // At least one hop, and every hop was 301 or 308.
    QString contentType;
    QString etag;
    QString lastModified;
    std::optional<qint64> retryAfterSeconds;
    std::shared_ptr<const QByteArray> body;  // Never null.
    qint64 bytesRead = 0;                    // Decoded bytes received.
    qint64 durationMs = 0;
    QString errorMessage;  // Never contains a URL.
};

// One finished request, kept for diagnostics. Holds a host, never a URL.
struct FetchStats {
    qint64 requestId = 0;
    FetchLane lane = FetchLane::Background;
    QString host;
    FetchStatus status = FetchStatus::NetworkError;
    int httpStatus = 0;
    qint64 bytesRead = 0;
    qint64 durationMs = 0;
};

}  // namespace tide::net
