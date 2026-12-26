#include "net/network_thread.h"

#include <utility>

#include "net/fetch_worker.h"

namespace tide::net {

NetworkThread::NetworkThread(FetcherOptions options)
    : options_(options), inbox_(std::make_shared<NetworkInbox>()) {}

NetworkThread::~NetworkThread() {
    shutdown();
}

QFuture<FetchResult> NetworkThread::submit(FetchRequest request) {
    auto pending = std::make_unique<PendingFetch>();
    pending->request = std::move(request);
    pending->promise.start();
    QFuture<FetchResult> future = pending->promise.future();
    {
        const std::lock_guard lock(inbox_->mutex);
        if (!inbox_->closed) {
            inbox_->fetches.push_back(std::move(pending));
        }
    }
    if (pending) {
        FetchResult result;
        result.requestId = pending->request.requestId;
        result.status = FetchStatus::Canceled;
        result.requestedUrl = pending->request.url;
        result.finalUrl = pending->request.url;
        result.body = std::make_shared<const QByteArray>();
        result.errorMessage = QStringLiteral("The network layer is shut down");
        pending->promise.addResult(std::move(result));
        pending->promise.finish();
        return future;
    }
    wake();
    return future;
}

void NetworkThread::cancel(qint64 requestId) {
    {
        const std::lock_guard lock(inbox_->mutex);
        inbox_->cancels.append(requestId);
    }
    wake();
}

void NetworkThread::abortAll() {
    {
        const std::lock_guard lock(inbox_->mutex);
        // Naming the queued requests one by one keeps a fetch() made after this call alive.
        for (const auto& pending : inbox_->fetches) {
            inbox_->cancels.append(pending->request.requestId);
        }
        inbox_->cancelAll = true;
    }
    wake();
}

void NetworkThread::setAllowPrivate(bool allow) {
    {
        const std::lock_guard lock(inbox_->mutex);
        inbox_->allowPrivate = allow;
    }
    wake();
}

FetcherSnapshot NetworkThread::snapshot() const {
    const std::lock_guard lock(inbox_->mutex);
    return inbox_->snapshot;
}

void NetworkThread::shutdown() {
    {
        const std::lock_guard lock(inbox_->mutex);
        inbox_->closed = true;
        inbox_->cancelAll = true;
    }
    quit();
    wait();
}

void NetworkThread::wake() {
    const std::lock_guard lock(workerMutex_);
    // Before run() publishes the worker there is nothing to wake: run() drains the inbox itself.
    if (worker_ != nullptr) {
        QMetaObject::invokeMethod(worker_, "drainInbox", Qt::QueuedConnection);
    }
}

void NetworkThread::run() {
    FetchWorker worker(options_, inbox_);
    {
        const std::lock_guard lock(workerMutex_);
        worker_ = &worker;
    }
    worker.drainInbox();
    bool closed = false;
    {
        // quit() has no effect before exec() starts, so a shutdown() that won the race is seen here.
        const std::lock_guard lock(inbox_->mutex);
        closed = inbox_->closed;
    }
    if (!closed) exec();
    {
        const std::lock_guard lock(workerMutex_);
        worker_ = nullptr;
    }
    // Resolves whatever arrived after the last wake-up; `closed` rejects anything later.
    worker.drainInbox();
}

}  // namespace tide::net
