// The network-thread half of HttpFetcher: queueing, guarding, redirects and streaming.
#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QHostAddress>
#include <QHostInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTimer>

#include <deque>
#include <memory>
#include <unordered_map>

#include "net/network_thread.h"
#include "net/rate_limiter.h"
#include "net/url_guard.h"

namespace tide::net {

class FetchWorker : public QObject {
    Q_OBJECT

public:
    FetchWorker(FetcherOptions options, std::shared_ptr<NetworkInbox> inbox);
    ~FetchWorker() override;

public slots:
    void drainInbox();

private:
    struct Job {
        std::unique_ptr<PendingFetch> pending;
        QUrl url;  // Current hop.
        int hops = 0;
        bool allHopsPermanent = true;
        bool crossedOrigin = false;
        bool retried = false;
        bool offeredHttp2 = false;  // By the request now in flight.
        bool http1Only = false;     // From the retry after HTTP/2 got no answer, redirects included.
        RateLimiter::Lease lease;
        QPointer<QNetworkReply> reply;
        QByteArray body;
        QElapsedTimer elapsed;
        QTimer deadline;

        const FetchRequest& request() const { return pending->request; }
    };

    struct CachedHost {
        QList<QHostAddress> addresses;
        QString error;
        qint64 expiresMs = 0;
    };

    void enqueue(std::unique_ptr<PendingFetch> pending);
    void schedulePump(qint64 delayMs);
    void pump();
    void begin(Job* job);
    void onHostResolved(const QString& host, const QHostInfo& info);
    void checkResolvedAndSend(qint64 id, const CachedHost& host);
    void send(Job* job);
    void onMetaData(qint64 id);
    void onReadyRead(qint64 id);
    void onFinished(qint64 id);
    void followRedirect(qint64 id, const QUrl& target, int httpStatus);
    void retryLater(qint64 id);
    // Completes the job and returns false when its current URL is not allowed.
    bool guardCurrentUrl(qint64 id);
    void complete(qint64 id, FetchStatus status, const QString& message);
    Job* find(qint64 id) const;
    void dropReply(Job* job);
    void publishSnapshot();

    QString hostKey(const QUrl& url) const;
    UrlPolicy policyFor(const Job& job) const;

    const FetcherOptions options_;
    std::shared_ptr<NetworkInbox> inbox_;
    bool allowPrivate_ = false;
    QNetworkAccessManager manager_;
    QByteArray scratch_;  // Every body is read through this one block.
    // The limiter outlives jobs_, whose leases point at it.
    RateLimiter limiter_;
    std::unordered_map<qint64, std::unique_ptr<Job>> jobs_;
    std::deque<qint64> waiting_;  // Jobs without a slot, in arrival order.
    QTimer pumpTimer_;
    QSet<QString> http1Hosts_;  // Answered over HTTP/1.1 after HTTP/2 got nothing.
    QHash<QString, CachedHost> dns_;
    QHash<QString, QVector<qint64>> dnsWaiters_;
    QVector<FetchStats> recent_;
    QElapsedTimer clock_;
};

}  // namespace tide::net
