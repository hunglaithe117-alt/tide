#include "net/http_fetcher.h"

#include <utility>

#include "net/network_thread.h"

namespace tide::net {

const char* fetchStatusName(FetchStatus status) noexcept {
    switch (status) {
        case FetchStatus::Ok: return "ok";
        case FetchStatus::NotModified: return "not_modified";
        case FetchStatus::HttpError: return "http_error";
        case FetchStatus::NetworkError: return "network_error";
        case FetchStatus::Timeout: return "timeout";
        case FetchStatus::TooLarge: return "too_large";
        case FetchStatus::TooManyRedirects: return "too_many_redirects";
        case FetchStatus::BlockedUrl: return "blocked_url";
        case FetchStatus::Canceled: return "canceled";
    }
    return "unknown";
}

HttpFetcher::HttpFetcher(FetcherOptions options)
    : thread_(std::make_unique<NetworkThread>(options)) {
    thread_->setObjectName(QStringLiteral("tide-net"));
    thread_->start();
}

HttpFetcher::~HttpFetcher() {
    shutdown();
}

QFuture<FetchResult> HttpFetcher::fetch(FetchRequest request) {
    if (request.requestId == 0) request.requestId = nextRequestId();
    return thread_->submit(std::move(request));
}

void HttpFetcher::cancel(qint64 requestId) {
    thread_->cancel(requestId);
}

void HttpFetcher::abortAll() {
    thread_->abortAll();
}

void HttpFetcher::setAllowPrivateNetworks(bool allow) {
    thread_->setAllowPrivate(allow);
}

FetcherSnapshot HttpFetcher::snapshot() const {
    return thread_->snapshot();
}

void HttpFetcher::shutdown() {
    thread_->shutdown();
}

}  // namespace tide::net
