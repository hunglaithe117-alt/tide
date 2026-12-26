// The thread behind HttpFetcher, and the state shared between it and callers.
//
// Requests cross threads through a mutex-guarded inbox; the queued event that wakes the worker
// carries no payload.
#pragma once

#include <QFuture>
#include <QPromise>
#include <QThread>
#include <QVector>

#include <memory>
#include <mutex>
#include <vector>

#include "net/fetch_types.h"
#include "net/http_fetcher.h"

namespace tide::net {

struct PendingFetch {
    FetchRequest request;
    QPromise<FetchResult> promise;
};

struct NetworkInbox {
    std::mutex mutex;
    std::vector<std::unique_ptr<PendingFetch>> fetches;
    QVector<qint64> cancels;
    bool cancelAll = false;  // Every request the worker already holds; not those in `fetches`.
    bool allowPrivate = false;
    bool closed = false;
    FetcherSnapshot snapshot;
};

class FetchWorker;

class NetworkThread : public QThread {
public:
    explicit NetworkThread(FetcherOptions options);
    ~NetworkThread() override;

    QFuture<FetchResult> submit(FetchRequest request);
    void cancel(qint64 requestId);
    void abortAll();
    void setAllowPrivate(bool allow);
    FetcherSnapshot snapshot() const;
    void shutdown();

protected:
    void run() override;

private:
    void wake();

    const FetcherOptions options_;
    std::shared_ptr<NetworkInbox> inbox_;
    std::mutex workerMutex_;         // Guards worker_, so wake() cannot race its destruction.
    FetchWorker* worker_ = nullptr;  // Lives on this thread, between run() start and end.
};

}  // namespace tide::net
