// A scriptable HTTP/1.1 server on 127.0.0.1 for tests. It runs on its own thread, misbehaves on
// request, and closes every connection when destroyed.
#pragma once

#include <QByteArray>
#include <QFuture>
#include <QHash>
#include <QList>
#include <QPair>
#include <QString>
#include <QThread>
#include <QUrl>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>

#include "net/http_fetcher.h"

namespace tide::test {

struct ScriptedRoute {
    enum class Mode { Respond, Stream, Trickle, Hang, CloseBeforeResponse };

    int statusCode = 200;
    QList<QPair<QByteArray, QByteArray>> headers;
    QByteArray body;
    Mode mode = Mode::Respond;
    qint64 streamBytes = 0;
    int trickleIntervalMs = 1000;
    int closeFirst = 0;     // This many requests get a closed connection, later ones the body.
    int ignoreFirst = 0;    // This many requests get no answer, later ones the body.
    QByteArray etag;        // Non-empty: 304 when If-None-Match equals it.
    int delayMs = 0;        // Nothing is sent before this has passed.

    ScriptedRoute& respond(int code, const QByteArray& content,
                           const QByteArray& contentType = "application/rss+xml");
    ScriptedRoute& status(int code);
    ScriptedRoute& header(const QByteArray& name, const QByteArray& value);
    ScriptedRoute& conditional(const QByteArray& tag);
    ScriptedRoute& gzip(const QByteArray& plain);
    ScriptedRoute& gzipBomb(int megabytes);
    ScriptedRoute& streamSize(qint64 bytes);
    ScriptedRoute& trickle(int intervalMs);
    ScriptedRoute& delay(int ms);
    ScriptedRoute& hangForever();
    ScriptedRoute& closeConnections(int count);
    ScriptedRoute& ignoreRequests(int count);
    ScriptedRoute& redirect(int code, const QByteArray& location);
};

struct RecordedRequest {
    QByteArray method;
    QByteArray path;
    QList<QPair<QByteArray, QByteArray>> headers;  // Names lowercased.
    QByteArray body;
    qint64 atMs = 0;  // Milliseconds since the fixture started.

    QByteArray header(const QByteArray& lowercaseName) const;
    int headerCount(const QByteArray& lowercaseName) const;
};

class LocalHttpFixture {
public:
    LocalHttpFixture();
    ~LocalHttpFixture();
    LocalHttpFixture(const LocalHttpFixture&) = delete;
    LocalHttpFixture& operator=(const LocalHttpFixture&) = delete;

    // Replaces the script for `path`. An unknown path answers 404.
    void route(const QByteArray& path, const ScriptedRoute& script);

    quint16 port() const { return port_; }
    QUrl url(const QByteArray& path) const;
    QByteArray absolute(const QByteArray& path) const { return url(path).toEncoded(); }

    int hits(const QByteArray& path) const;
    QList<RecordedRequest> requests() const;
    // Sockets the server still holds open.
    int openConnections() const { return open_.load(); }

    net::FetchRequest request(const QByteArray& path,
                              net::FetchLane lane = net::FetchLane::Interactive) const;

private:
    friend class FixtureServer;

    mutable std::mutex mutex_;
    QHash<QByteArray, ScriptedRoute> routes_;
    QHash<QByteArray, int> hits_;
    QList<RecordedRequest> requests_;
    std::atomic<int> open_{0};
    quint16 port_ = 0;
    std::unique_ptr<QThread> thread_;
};

// Options that let a fetcher reach the fixture. `distinctPorts` makes each server its own host.
net::FetcherOptions fixtureOptions(bool distinctPorts = false);

// Waits for a future that finishes on another thread, and pumps events for this one. Returns false
// on timeout.
bool waitFor(const std::function<bool()>& condition, int timeoutMs = 10'000);

net::FetchResult await(QFuture<net::FetchResult> future, int timeoutMs = 10'000);

}  // namespace tide::test
