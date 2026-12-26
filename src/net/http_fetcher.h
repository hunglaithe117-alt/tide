// The app's only HTTP client.
//
// HttpFetcher is a thread-safe facade: fetch() and cancel() may be called from any thread, and all
// socket work happens on a network thread it owns. Redirects are followed by hand so that every hop
// passes UrlGuard, and the body cap is enforced while bytes arrive.
#pragma once

#include <QFuture>
#include <QStringList>
#include <QVector>

#include <atomic>
#include <memory>

#include "net/fetch_types.h"

namespace tide::net {

class NetworkThread;

struct FetcherOptions {
    // Tests only: lets every FetchKind reach loopback, where the fixture servers listen.
    bool allowLoopbackForTests = false;
    // Tests only: counts host:port as the host, so several local servers act as distinct hosts.
    bool portInHostKeyForTests = false;
    int inactivityTimeoutMs = 15'000;
    // Tests only: the fixture server has no TLS, so this offers it HTTP/2 over plain http.
    bool http2OverCleartextForTests = false;
};

struct FetcherSnapshot {
    int activeInteractive = 0;
    int activeBackground = 0;
    int queued = 0;
    QStringList activeHosts;
    QVector<FetchStats> recent;  // Oldest first.
};

class HttpFetcher {
public:
    explicit HttpFetcher(FetcherOptions options = {});
    ~HttpFetcher();

    HttpFetcher(const HttpFetcher&) = delete;
    HttpFetcher& operator=(const HttpFetcher&) = delete;

    // Always resolves with a FetchResult, including for blocked and canceled requests. The future
    // finishes on the network thread; attach continuations with a receiver object.
    QFuture<FetchResult> fetch(FetchRequest request);

    // Reserve an id before fetch() to be able to cancel that request.
    qint64 nextRequestId() { return nextId_.fetch_add(1); }

    // Resolves the request as Canceled. Unknown and finished ids are ignored.
    void cancel(qint64 requestId);
    void abortAll();

    // Mirrors `network.allow_local_feeds`: permits LAN addresses for every kind.
    void setAllowPrivateNetworks(bool allow);

    FetcherSnapshot snapshot() const;

    // Aborts everything and joins the network thread. Later fetches resolve as Canceled.
    void shutdown();

private:
    std::atomic<qint64> nextId_{1};
    std::unique_ptr<NetworkThread> thread_;
};

}  // namespace tide::net
