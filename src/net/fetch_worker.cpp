#include "net/fetch_worker.h"

#include <QSet>
#include <QDateTime>
#include <QNetworkProxyFactory>
#include <QNetworkRequest>
#include <QRandomGenerator>

#include <algorithm>
#include <string>
#include <utility>

#include "core/log.h"
#include "net/retry_after.h"

namespace tide::net {
namespace {

// Webhook addresses are credentials, wherever they are hosted: only the host may be logged.
QUrl loggableUrl(FetchKind kind, const QUrl& url) {
    if (kind != FetchKind::Outbox) return url;
    QUrl origin;
    origin.setScheme(url.scheme());
    origin.setHost(url.host());
    return origin;
}

// A small buffer holds a fast sender back in many small pieces, which costs more memory.
constexpr qint64 kReadBufferBytes = 1024 * 1024;
constexpr qint64 kChunkBytes = 64 * 1024;
// A body that outgrows this gets room for the whole cap at once.
constexpr qint64 kGrowByDoublingBytes = 1024 * 1024;
constexpr qint64 kMaxReservedBytes = 64 * 1024 * 1024;
constexpr qint64 kDnsTtlMs = 60'000;
constexpr int kMaxCachedHosts = 512;
constexpr int kMaxRecentStats = 100;
constexpr int kRetryDelayMs = 500;
constexpr int kRetryJitterMs = 250;

bool isRedirectStatus(int status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

bool sameOrigin(const QUrl& a, const QUrl& b) {
    const auto port = [](const QUrl& url) {
        return url.port(url.scheme() == QLatin1String("https") ? 443 : 80);
    };
    return a.scheme() == b.scheme() && canonicalHostKey(a) == canonicalHostKey(b)
           && port(a) == port(b);
}

// QNetworkReply reports a 4xx or 5xx response as an error too; those still carry a response.
bool hasHttpResponse(QNetworkReply::NetworkError error) {
    return error == QNetworkReply::NoError || (error > 200 && error < 300)
           || (error > 400 && error < 500);
}

// Qt's own error strings can contain the URL, which must not reach a log or the database.
QString describe(QNetworkReply::NetworkError error) {
    switch (error) {
        case QNetworkReply::ConnectionRefusedError: return QStringLiteral("Connection refused");
        case QNetworkReply::RemoteHostClosedError:
            return QStringLiteral("The server closed the connection");
        case QNetworkReply::HostNotFoundError: return QStringLiteral("Server not found");
        case QNetworkReply::SslHandshakeFailedError:
            return QStringLiteral("Could not establish a secure connection");
        case QNetworkReply::TemporaryNetworkFailureError:
        case QNetworkReply::NetworkSessionFailedError:
            return QStringLiteral("The network connection was lost");
        default: return QStringLiteral("Network error %1").arg(static_cast<int>(error));
    }
}

QString attributeText(const QNetworkReply& reply, const char* name) {
    return QString::fromLatin1(reply.rawHeader(name));
}

}  // namespace

FetchWorker::FetchWorker(FetcherOptions options, std::shared_ptr<NetworkInbox> inbox)
    : options_(options), inbox_(std::move(inbox)) {
    // A proxy would answer for the loopback fixture servers.
    if (!options_.allowLoopbackForTests) {
        QNetworkProxyFactory::setUseSystemConfiguration(true);
    }
    pumpTimer_.setSingleShot(true);
    connect(&pumpTimer_, &QTimer::timeout, this, &FetchWorker::pump);
    clock_.start();
}

FetchWorker::~FetchWorker() {
    for (auto& entry : jobs_) dropReply(entry.second.get());
}

void FetchWorker::drainInbox() {
    std::vector<std::unique_ptr<PendingFetch>> fetches;
    QVector<qint64> cancels;
    bool cancelHeld = false;
    bool closed = false;
    {
        const std::lock_guard lock(inbox_->mutex);
        fetches.swap(inbox_->fetches);
        cancels.swap(inbox_->cancels);
        cancelHeld = std::exchange(inbox_->cancelAll, false);
        allowPrivate_ = inbox_->allowPrivate;
        closed = inbox_->closed;
    }

    const auto cancelEverything = [this] {
        std::vector<qint64> ids;
        ids.reserve(jobs_.size());
        for (const auto& entry : jobs_) ids.push_back(entry.first);
        for (const qint64 id : ids) complete(id, FetchStatus::Canceled, QStringLiteral("Canceled"));
    };

    if (cancelHeld) cancelEverything();
    for (auto& pending : fetches) enqueue(std::move(pending));
    for (const qint64 id : cancels) {
        complete(id, FetchStatus::Canceled, QStringLiteral("Canceled"));
    }
    if (closed) cancelEverything();
}

void FetchWorker::enqueue(std::unique_ptr<PendingFetch> pending) {
    const qint64 id = pending->request.requestId;
    if (jobs_.count(id) != 0) {
        core::Logger::get("net")->error("request id {} is already in use", id);
        FetchResult result;
        result.requestId = id;
        result.status = FetchStatus::Canceled;
        result.requestedUrl = pending->request.url;
        result.finalUrl = pending->request.url;
        result.body = std::make_shared<const QByteArray>();
        result.errorMessage = QStringLiteral("Duplicate request id");
        pending->promise.addResult(std::move(result));
        pending->promise.finish();
        return;
    }

    auto job = std::make_unique<Job>();
    job->url = pending->request.url;
    job->pending = std::move(pending);
    job->deadline.setSingleShot(true);
    // Queued, because complete() destroys the timer that is emitting.
    connect(&job->deadline, &QTimer::timeout, this,
            [this, id] {
                complete(id, FetchStatus::Timeout,
                         QStringLiteral("The server took too long to respond"));
            },
            Qt::QueuedConnection);
    jobs_.emplace(id, std::move(job));

    if (!guardCurrentUrl(id)) return;
    waiting_.push_back(id);
    schedulePump(0);
}

bool FetchWorker::guardCurrentUrl(qint64 id) {
    Job* job = find(id);
    if (job->request().allowLocalhost && !UrlGuard::mayAllowLocalhost(job->request().kind)) {
        core::Logger::get("net")->error("allowLocalhost is not permitted for this request kind");
        complete(id, FetchStatus::BlockedUrl, QStringLiteral("This address is not allowed"));
        return false;
    }
    switch (UrlGuard::check(job->url, policyFor(*job))) {
        case UrlVerdict::Allowed: return true;
        case UrlVerdict::BlockedScheme:
            complete(id, FetchStatus::BlockedUrl,
                     QStringLiteral("Only http and https addresses are supported"));
            return false;
        case UrlVerdict::BlockedAddress:
            complete(id, FetchStatus::BlockedUrl, QStringLiteral("This address is not allowed"));
            return false;
        case UrlVerdict::BlockedPrivate:
            complete(id, FetchStatus::BlockedUrl,
                     QStringLiteral("Local network addresses are turned off in Settings"));
            return false;
    }
    return false;
}

UrlPolicy FetchWorker::policyFor(const Job& job) const {
    // Permission to reach a local endpoint is for the address the user typed, not for wherever a
    // remote server redirects.
    const bool local = job.request().allowLocalhost && !job.crossedOrigin;
    UrlPolicy policy;
    policy.allowLoopback = local || options_.allowLoopbackForTests;
    policy.allowPrivate = local || allowPrivate_;
    return policy;
}

QString FetchWorker::hostKey(const QUrl& url) const {
    const QString host = canonicalHostKey(url);
    if (!options_.portInHostKeyForTests) return host;
    return host + QLatin1Char(':') + QString::number(url.port(80));
}

void FetchWorker::schedulePump(qint64 delayMs) {
    if (pumpTimer_.isActive() && pumpTimer_.remainingTime() <= delayMs) return;
    pumpTimer_.start(static_cast<int>(delayMs));
}

void FetchWorker::pump() {
    std::optional<qint64> nextTryMs;
    std::deque<qint64> stillWaiting;
    std::deque<qint64> candidates;
    candidates.swap(waiting_);
    // A host's gap can run out while this loop runs. Without this, a younger request for that
    // host would then go before the older one that was just refused.
    QSet<QString> refused;

    for (const qint64 id : candidates) {
        Job* job = find(id);
        if (job == nullptr) continue;
        const QString host = hostKey(job->url);
        const QString slot = QString::number(static_cast<int>(job->request().lane)) + host;
        if (refused.contains(slot)) {
            stillWaiting.push_back(id);
            continue;
        }
        RateLimiter::Attempt attempt = limiter_.tryAcquire(job->request().lane, host);
        if (!attempt.lease.isHeld()) {
            refused.insert(slot);
            stillWaiting.push_back(id);
            // Without a gap to wait out, complete() pumps again when a slot frees.
            const qint64 retryMs = attempt.retryAfterMs.value_or(0);
            if (retryMs > 0) nextTryMs = std::min(nextTryMs.value_or(retryMs), retryMs);
            continue;
        }
        job->lease = std::move(attempt.lease);
        begin(job);
    }

    // begin() can finish a job at once, and anything queued meanwhile goes behind older requests.
    waiting_.insert(waiting_.begin(), stillWaiting.begin(), stillWaiting.end());
    if (nextTryMs) schedulePump(*nextTryMs);
    publishSnapshot();
}

void FetchWorker::begin(Job* job) {
    const qint64 id = job->request().requestId;
    if (!job->elapsed.isValid()) {
        job->elapsed.start();
        // One deadline spans every hop and the retry. Time spent waiting for a slot is not counted.
        job->deadline.start(job->request().hardTimeoutMs);
    }

    const QString host = canonicalHostKey(job->url);
    QHostAddress literal;
    if (literal.setAddress(job->url.host())) {
        send(job);  // guardCurrentUrl() has checked the address itself.
        return;
    }

    const auto cached = dns_.constFind(host);
    if (cached != dns_.constEnd() && cached->expiresMs > clock_.elapsed()) {
        checkResolvedAndSend(id, *cached);
        return;
    }
    QVector<qint64>& waiters = dnsWaiters_[host];
    waiters.append(id);
    if (waiters.size() == 1) {
        QHostInfo::lookupHost(host, this,
                              [this, host](const QHostInfo& info) { onHostResolved(host, info); });
    }
}

void FetchWorker::onHostResolved(const QString& host, const QHostInfo& info) {
    CachedHost entry;
    entry.addresses = info.addresses();
    if (info.error() != QHostInfo::NoError || entry.addresses.isEmpty()) {
        entry.error = QStringLiteral("Server not found");
    } else {
        // Failures are not cached: the usual cause is a network that is just coming back.
        entry.expiresMs = clock_.elapsed() + kDnsTtlMs;
        if (dns_.size() >= kMaxCachedHosts) dns_.clear();
        dns_.insert(host, entry);
    }
    const QVector<qint64> waiters = dnsWaiters_.take(host);
    for (const qint64 id : waiters) checkResolvedAndSend(id, entry);
}

// Known limitation: QNetworkAccessManager resolves the name again when it connects, so a server
// that changes its DNS answer between the two lookups (DNS rebinding) can pass this check. Qt has
// no hook to pin the address or to inspect the peer before the request is written.
void FetchWorker::checkResolvedAndSend(qint64 id, const CachedHost& host) {
    Job* job = find(id);
    if (job == nullptr) return;
    if (!host.error.isEmpty()) {
        complete(id, FetchStatus::NetworkError, host.error);
        return;
    }
    const UrlPolicy policy = policyFor(*job);
    for (const QHostAddress& address : host.addresses) {
        if (UrlGuard::checkAddress(address, policy) != UrlVerdict::Allowed) {
            complete(id, FetchStatus::BlockedUrl, QStringLiteral("This address is not allowed"));
            return;
        }
    }
    send(job);
}

void FetchWorker::send(Job* job) {
    const FetchRequest& fetch = job->request();
    const qint64 id = fetch.requestId;

    QUrl url = job->url;
    url.setFragment(QString());
    QNetworkRequest request(url);
    // Redirects are followed by hand: every hop has to pass UrlGuard.
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute,
                         QNetworkRequest::AlwaysNetwork);
    request.setTransferTimeout(options_.inactivityTimeoutMs);
    // Qt's compression-ratio check rejects legitimate, highly repetitive feeds. onReadyRead()
    // bounds the decoded size instead.
    request.setDecompressedSafetyCheckThreshold(-1);
    // No Accept-Encoding: setting it by hand turns off Qt's transparent decompression.
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Tide/0.1 (+local; macOS)"));
    if (!fetch.acceptHeader.isEmpty()) request.setRawHeader("Accept", fetch.acceptHeader.toUtf8());
    if (!job->crossedOrigin) {
        if (!fetch.etag.isEmpty()) request.setRawHeader("If-None-Match", fetch.etag.toUtf8());
        if (!fetch.lastModified.isEmpty()) {
            request.setRawHeader("If-Modified-Since", fetch.lastModified.toUtf8());
        }
        for (const auto& header : fetch.extraHeaders) {
            request.setRawHeader(header.first, header.second);
        }
    }

    const bool http2 = !job->http1Only && !http1Hosts_.contains(hostKey(job->url))
                       && (url.scheme() == QLatin1String("https")
                           || options_.http2OverCleartextForTests);
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, http2);
    if (options_.http2OverCleartextForTests) {
        request.setAttribute(QNetworkRequest::Http2CleartextAllowedAttribute, http2);
    }
    job->offeredHttp2 = http2;

    job->body.clear();
    QNetworkReply* reply = nullptr;
    if (fetch.method == "POST") {
        if (!request.hasRawHeader("Content-Type")) {
            request.setRawHeader("Content-Type", "application/octet-stream");
        }
        reply = manager_.post(request, fetch.postBody);
    } else if (fetch.method == "HEAD") {
        reply = manager_.head(request);
    } else {
        reply = manager_.get(request);
    }
    reply->setReadBufferSize(kReadBufferBytes);
    job->reply = reply;
    connect(reply, &QNetworkReply::metaDataChanged, this, [this, id] { onMetaData(id); });
    connect(reply, &QNetworkReply::readyRead, this, [this, id] { onReadyRead(id); });
    connect(reply, &QNetworkReply::finished, this, [this, id] { onFinished(id); });
}

void FetchWorker::onMetaData(qint64 id) {
    Job* job = find(id);
    if (job == nullptr || job->reply == nullptr) return;
    // Remembered only once HTTP/1.1 has answered, so a server that is merely down is not marked.
    if (job->http1Only) http1Hosts_.insert(hostKey(job->url));
    const int status =
            job->reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray location = job->reply->rawHeader("Location");
    if (isRedirectStatus(status) && !location.isEmpty()) {
        followRedirect(id, job->url.resolved(QUrl::fromEncoded(location)), status);
        return;
    }
    if (job->request().method == "HEAD") return;
    bool ok = false;
    const qint64 declared = job->reply->rawHeader("Content-Length").toLongLong(&ok);
    if (ok && declared > job->request().maxBytes) {
        complete(id, FetchStatus::TooLarge, QStringLiteral("The response is too large"));
    }
}

void FetchWorker::onReadyRead(qint64 id) {
    Job* job = find(id);
    if (job == nullptr || job->reply == nullptr) return;
    // The cap is enforced on decoded bytes as they arrive. Waiting for finished() would let a small
    // gzip file expand to gigabytes in memory first.
    // Allocating a block per read leaves the allocator holding megabytes of them.
    scratch_.resize(kChunkBytes);
    while (true) {
        const qint64 count = job->reply->read(scratch_.data(), scratch_.size());
        if (count <= 0) return;
        if (job->body.size() + count > job->request().maxBytes) {
            complete(id, FetchStatus::TooLarge, QStringLiteral("The response is too large"));
            return;
        }
        // Doubling a large buffer holds the old and the new block at once, which for a body near
        // the cap is far more than the cap. Reserved pages cost nothing until they are written.
        const qsizetype needed = job->body.size() + count;
        if (needed > job->body.capacity() && needed > kGrowByDoublingBytes) {
            const qint64 room = std::min(job->request().maxBytes, kMaxReservedBytes);
            job->body.reserve(std::max<qint64>(room, needed));
        }
        job->body.append(scratch_.constData(), count);
    }
}

void FetchWorker::onFinished(qint64 id) {
    onReadyRead(id);
    Job* job = find(id);
    if (job == nullptr || job->reply == nullptr) return;

    const QNetworkReply::NetworkError error = job->reply->error();
    const int status =
            job->reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (hasHttpResponse(error) && status > 0) {
        if (status == 304) {
            complete(id, FetchStatus::NotModified, QString());
        } else if (status >= 200 && status < 300) {
            complete(id, FetchStatus::Ok, QString());
        } else {
            complete(id, FetchStatus::HttpError, QStringLiteral("HTTP %1").arg(status));
        }
        return;
    }
    // Our own aborts disconnect the reply first, so a cancellation seen here is Qt's transfer
    // timeout.
    if (error == QNetworkReply::OperationCanceledError || error == QNetworkReply::TimeoutError) {
        // Qt does not fall back to IPv4 on an HTTP/2 connection, so a server whose IPv6 address
        // is dead never answers. Over HTTP/1.1 Qt tries both.
        if (job->offeredHttp2 && status == 0 && job->body.isEmpty()
            && job->request().method == "GET") {
            job->http1Only = true;
            retryLater(id);
            return;
        }
        complete(id, FetchStatus::Timeout, QStringLiteral("The server stopped responding"));
        return;
    }
    if (error == QNetworkReply::RemoteHostClosedError && status == 0 && job->body.isEmpty()
        && job->request().method == "GET" && !job->retried) {
        retryLater(id);
        return;
    }
    complete(id, FetchStatus::NetworkError, describe(error));
}

void FetchWorker::retryLater(qint64 id) {
    Job* job = find(id);
    job->retried = true;
    dropReply(job);
    job->lease.release();
    schedulePump(0);
    const int delayMs = kRetryDelayMs + QRandomGenerator::global()->bounded(kRetryJitterMs);
    QTimer::singleShot(delayMs, this, [this, id] {
        if (find(id) == nullptr) return;
        waiting_.push_back(id);
        schedulePump(0);
    });
}

void FetchWorker::followRedirect(qint64 id, const QUrl& target, int httpStatus) {
    Job* job = find(id);
    FetchRequest& request = job->pending->request;
    if (job->hops >= request.maxRedirects) {
        complete(id, FetchStatus::TooManyRedirects, QStringLiteral("Too many redirects"));
        return;
    }

    const bool downgrade = job->url.scheme() == QLatin1String("https")
                           && target.scheme() == QLatin1String("http");
    const bool carriesUserData = !UrlGuard::mayDowngrade(request.kind);
    if (downgrade && carriesUserData) {
        complete(id, FetchStatus::BlockedUrl,
                 QStringLiteral("The server redirected to an insecure address"));
        return;
    }
    if (downgrade) {
        core::logUrl(core::Logger::get("net"), spdlog::level::warn, "redirect leaves https",
                     loggableUrl(request.kind, target));
    }

    const bool becomesGet = httpStatus == 303 || (request.method == "POST" && httpStatus < 303);
    if (becomesGet && request.method == "POST") {
        if (carriesUserData) {
            // Following would silently drop the payload and report a delivery that never happened.
            complete(id, FetchStatus::HttpError,
                     QStringLiteral("HTTP %1: the server redirected the request").arg(httpStatus));
            return;
        }
        request.method = "GET";
        request.postBody.clear();
    }

    ++job->hops;
    job->allHopsPermanent = job->allHopsPermanent && (httpStatus == 301 || httpStatus == 308);
    job->crossedOrigin = job->crossedOrigin || !sameOrigin(job->url, target);
    dropReply(job);
    job->url = target;
    if (!guardCurrentUrl(id)) return;
    // The next hop may be another host, so it competes for a slot like any other request.
    job->lease.release();
    waiting_.push_front(id);
    schedulePump(0);
}

void FetchWorker::complete(qint64 id, FetchStatus status, const QString& message) {
    const auto it = jobs_.find(id);
    if (it == jobs_.end()) return;
    const std::unique_ptr<Job> job = std::move(it->second);
    jobs_.erase(it);

    FetchResult result;
    result.requestId = id;
    result.status = status;
    result.requestedUrl = job->request().url;
    result.finalUrl = job->url;
    result.permanentRedirect = job->hops > 0 && job->allHopsPermanent;
    result.errorMessage = message;
    result.bytesRead = job->body.size();
    result.durationMs = job->elapsed.isValid() ? job->elapsed.elapsed() : 0;
    if (job->reply != nullptr) {
        const QNetworkReply& reply = *job->reply;
        result.httpStatus = reply.attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        result.contentType = attributeText(reply, "Content-Type");
        result.etag = attributeText(reply, "ETag");
        result.lastModified = attributeText(reply, "Last-Modified");
        result.retryAfterSeconds = parseRetryAfter(reply.rawHeader("Retry-After"),
                                                   QDateTime::currentSecsSinceEpoch());
    }
    const bool hasBody = status == FetchStatus::Ok || status == FetchStatus::HttpError;
    result.body = hasBody ? std::make_shared<const QByteArray>(std::move(job->body))
                          : std::make_shared<const QByteArray>();
    dropReply(job.get());
    job->lease.release();

    FetchStats stats;
    stats.requestId = id;
    stats.lane = job->request().lane;
    stats.host = canonicalHostKey(job->url);
    stats.status = status;
    stats.httpStatus = result.httpStatus;
    stats.bytesRead = result.bytesRead;
    stats.durationMs = result.durationMs;
    if (recent_.size() >= kMaxRecentStats) recent_.removeFirst();
    recent_.append(stats);

    const std::string outcome = std::string("fetch ") + fetchStatusName(status)
                                + " http=" + std::to_string(result.httpStatus)
                                + " bytes=" + std::to_string(result.bytesRead)
                                + " ms=" + std::to_string(result.durationMs);
    core::logUrl(core::Logger::get("net"), spdlog::level::debug, outcome,
                 loggableUrl(job->request().kind, result.requestedUrl));

    // Callers that see the future finish must also see its slot free.
    publishSnapshot();
    job->pending->promise.addResult(std::move(result));
    job->pending->promise.finish();
    schedulePump(0);
}

FetchWorker::Job* FetchWorker::find(qint64 id) const {
    const auto it = jobs_.find(id);
    return it == jobs_.end() ? nullptr : it->second.get();
}

void FetchWorker::dropReply(Job* job) {
    QNetworkReply* reply = job->reply;
    job->reply = nullptr;
    if (reply == nullptr) return;
    // abort() emits finished() synchronously; disconnecting first keeps it from re-entering.
    reply->disconnect(this);
    if (!reply->isFinished()) reply->abort();
    reply->deleteLater();
}

void FetchWorker::publishSnapshot() {
    FetcherSnapshot snapshot;
    snapshot.activeInteractive = limiter_.activeCount(FetchLane::Interactive);
    snapshot.activeBackground = limiter_.activeCount(FetchLane::Background);
    snapshot.activeHosts = limiter_.activeHosts(FetchLane::Interactive)
                           + limiter_.activeHosts(FetchLane::Background);
    snapshot.queued = static_cast<int>(waiting_.size());
    snapshot.recent = recent_;
    const std::lock_guard lock(inbox_->mutex);
    inbox_->snapshot = std::move(snapshot);
}

}  // namespace tide::net
