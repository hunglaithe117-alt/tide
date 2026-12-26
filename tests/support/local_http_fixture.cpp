#include "support/local_http_fixture.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include <algorithm>
#include <array>
#include <future>
#include <memory>
#include <stdexcept>

namespace tide::test {
namespace {

quint32 crc32(const QByteArray& data) {
    quint32 crc = 0xffffffffU;
    for (const char byte : data) {
        crc ^= static_cast<quint8>(byte);
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}

void appendLittleEndian(QByteArray* out, quint32 value) {
    for (int shift = 0; shift < 32; shift += 8) out->append(static_cast<char>(value >> shift));
}

// qCompress() emits a 4-byte length and a zlib stream; gzip wants the bare deflate data inside.
QByteArray gzipped(const QByteArray& plain) {
    const QByteArray zlib = qCompress(plain, 9);
    QByteArray out("\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\xff", 10);
    out.append(zlib.mid(6, zlib.size() - 10));
    appendLittleEndian(&out, crc32(plain));
    appendLittleEndian(&out, static_cast<quint32>(plain.size()));
    return out;
}

}  // namespace

ScriptedRoute& ScriptedRoute::respond(int code, const QByteArray& content,
                                      const QByteArray& contentType) {
    statusCode = code;
    body = content;
    return header("Content-Type", contentType);
}
ScriptedRoute& ScriptedRoute::status(int code) {
    statusCode = code;
    return *this;
}
ScriptedRoute& ScriptedRoute::header(const QByteArray& name, const QByteArray& value) {
    headers.append({name, value});
    return *this;
}
ScriptedRoute& ScriptedRoute::conditional(const QByteArray& tag) {
    etag = tag;
    return header("ETag", tag);
}
ScriptedRoute& ScriptedRoute::gzip(const QByteArray& plain) {
    body = gzipped(plain);
    return header("Content-Encoding", "gzip");
}
ScriptedRoute& ScriptedRoute::gzipBomb(int megabytes) {
    return gzip(QByteArray(qsizetype{megabytes} * 1024 * 1024, 'a'));
}
ScriptedRoute& ScriptedRoute::streamSize(qint64 bytes) {
    mode = Mode::Stream;
    streamBytes = bytes;
    return *this;
}
ScriptedRoute& ScriptedRoute::trickle(int intervalMs) {
    mode = Mode::Trickle;
    trickleIntervalMs = intervalMs;
    return *this;
}
ScriptedRoute& ScriptedRoute::delay(int ms) {
    delayMs = ms;
    return *this;
}
ScriptedRoute& ScriptedRoute::hangForever() {
    mode = Mode::Hang;
    return *this;
}
ScriptedRoute& ScriptedRoute::closeConnections(int count) {
    closeFirst = count;
    return *this;
}
ScriptedRoute& ScriptedRoute::ignoreRequests(int count) {
    ignoreFirst = count;
    return *this;
}
ScriptedRoute& ScriptedRoute::redirect(int code, const QByteArray& location) {
    statusCode = code;
    return header("Location", location);
}

QByteArray RecordedRequest::header(const QByteArray& lowercaseName) const {
    for (const auto& entry : headers) {
        if (entry.first == lowercaseName) return entry.second;
    }
    return {};
}

int RecordedRequest::headerCount(const QByteArray& lowercaseName) const {
    return static_cast<int>(std::count_if(headers.begin(), headers.end(), [&](const auto& entry) {
        return entry.first == lowercaseName;
    }));
}

// Lives on the fixture thread.
class FixtureServer : public QTcpServer {
public:
    explicit FixtureServer(LocalHttpFixture* fixture) : fixture_(fixture) { clock_.start(); }

protected:
    void incomingConnection(qintptr descriptor) override {
        auto* socket = new QTcpSocket(this);
        socket->setSocketDescriptor(descriptor);
        fixture_->open_.fetch_add(1);
        connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
            fixture_->open_.fetch_sub(1);
            socket->deleteLater();
        });
        auto buffer = std::make_shared<QByteArray>();
        connect(socket, &QTcpSocket::readyRead, this, [this, socket, buffer] {
            buffer->append(socket->readAll());
            handle(socket, buffer.get());
        });
    }

private:
    void handle(QTcpSocket* socket, QByteArray* buffer) {
        const qsizetype headerEnd = buffer->indexOf("\r\n\r\n");
        if (headerEnd < 0) return;
        QList<QByteArray> lines = buffer->left(headerEnd).split('\n');
        const QList<QByteArray> requestLine = lines.takeFirst().trimmed().split(' ');
        RecordedRequest request;
        request.method = requestLine.value(0);
        request.path = requestLine.value(1);
        request.atMs = clock_.elapsed();
        for (const QByteArray& line : lines) {
            const qsizetype colon = line.indexOf(':');
            request.headers.append(
                    {line.left(colon).trimmed().toLower(), line.mid(colon + 1).trimmed()});
        }
        const qsizetype length = request.header("content-length").toLongLong();
        if (buffer->size() < headerEnd + 4 + length) return;
        request.body = buffer->mid(headerEnd + 4, length);
        buffer->clear();

        ScriptedRoute script;
        script.statusCode = 404;
        int hit = 0;
        {
            const std::lock_guard lock(fixture_->mutex_);
            hit = ++fixture_->hits_[request.path];
            fixture_->requests_.append(request);
            const auto it = fixture_->routes_.constFind(request.path);
            if (it != fixture_->routes_.constEnd()) script = *it;
        }
        answer(socket, request, script, hit);
    }

    void answer(QTcpSocket* socket, const RecordedRequest& request, const ScriptedRoute& script,
                int hit) {
        if (script.delayMs > 0) {
            ScriptedRoute now = script;
            now.delayMs = 0;
            QTimer::singleShot(script.delayMs, socket,
                               [this, socket, request, now, hit] {
                                   answer(socket, request, now, hit);
                               });
            return;
        }
        if (hit <= script.closeFirst) {
            socket->disconnectFromHost();
            return;
        }
        if (script.mode == ScriptedRoute::Mode::Hang || hit <= script.ignoreFirst) return;

        const bool notModified =
                !script.etag.isEmpty() && request.header("if-none-match") == script.etag;
        const int code = notModified ? 304 : script.statusCode;
        QByteArray head = "HTTP/1.1 " + QByteArray::number(code) + " Scripted\r\n";
        bool hasLength = false;
        for (const auto& header : script.headers) {
            hasLength = hasLength || header.first.compare("content-length", Qt::CaseInsensitive) == 0;
            head += header.first + ": " + header.second + "\r\n";
        }
        if (script.mode == ScriptedRoute::Mode::Respond && !hasLength && code != 304) {
            head += "Content-Length: " + QByteArray::number(script.body.size()) + "\r\n";
        }
        head += "Connection: close\r\n\r\n";
        socket->write(head);
        if (notModified || request.method == "HEAD") {
            socket->disconnectFromHost();
            return;
        }

        switch (script.mode) {
            case ScriptedRoute::Mode::Respond:
                socket->write(script.body);
                // A Content-Length larger than the body leaves the client waiting, as intended.
                if (!hasLength) socket->disconnectFromHost();
                return;
            case ScriptedRoute::Mode::Stream: stream(socket, script.streamBytes); return;
            case ScriptedRoute::Mode::Trickle: {
                auto* timer = new QTimer(socket);
                connect(timer, &QTimer::timeout, socket, [socket] {
                    socket->write("x");
                    socket->flush();
                });
                timer->start(script.trickleIntervalMs);
                return;
            }
            case ScriptedRoute::Mode::Hang:
            case ScriptedRoute::Mode::CloseBeforeResponse: return;
        }
    }

    // Writes only as fast as the client reads, so the test process never holds the whole body.
    void stream(QTcpSocket* socket, qint64 total) {
        auto left = std::make_shared<qint64>(total);
        const auto pushMore = [socket, left] {
            while (*left > 0 && socket->bytesToWrite() < 256 * 1024) {
                const qint64 size = std::min<qint64>(*left, 64 * 1024);
                socket->write(QByteArray(size, 'x'));
                *left -= size;
            }
            if (*left == 0) socket->disconnectFromHost();
        };
        connect(socket, &QTcpSocket::bytesWritten, socket, pushMore);
        pushMore();
    }

    LocalHttpFixture* fixture_;
    QElapsedTimer clock_;
};

LocalHttpFixture::LocalHttpFixture() {
    std::promise<quint16> started;
    std::future<quint16> port = started.get_future();
    thread_.reset(QThread::create([this, &started] {
        FixtureServer server(this);
        server.listen(QHostAddress::LocalHost, 0);
        started.set_value(server.serverPort());
        QEventLoop loop;
        // The loop ends when the thread is asked to quit.
        loop.exec();
    }));
    thread_->start();
    port_ = port.get();
    if (port_ == 0) throw std::runtime_error("the HTTP fixture could not listen");
}

LocalHttpFixture::~LocalHttpFixture() {
    // quit() is lost when the event loop has not started, so repeat it until the thread ends.
    do {
        thread_->quit();
    } while (!thread_->wait(20));
}

void LocalHttpFixture::route(const QByteArray& path, const ScriptedRoute& script) {
    const std::lock_guard lock(mutex_);
    routes_.insert(path, script);
}

QUrl LocalHttpFixture::url(const QByteArray& path) const {
    return QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(port_).arg(QString::fromLatin1(path)));
}

int LocalHttpFixture::hits(const QByteArray& path) const {
    const std::lock_guard lock(mutex_);
    return hits_.value(path);
}

QList<RecordedRequest> LocalHttpFixture::requests() const {
    const std::lock_guard lock(mutex_);
    return requests_;
}

net::FetchRequest LocalHttpFixture::request(const QByteArray& path, net::FetchLane lane) const {
    net::FetchRequest request;
    request.url = url(path);
    request.lane = lane;
    return request;
}

net::FetcherOptions fixtureOptions(bool distinctPorts) {
    net::FetcherOptions options;
    options.allowLoopbackForTests = true;
    options.portInHostKeyForTests = distinctPorts;
    return options;
}

bool waitFor(const std::function<bool()>& condition, int timeoutMs) {
    const QDeadlineTimer deadline(timeoutMs);
    while (!condition()) {
        if (deadline.hasExpired()) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return true;
}

net::FetchResult await(QFuture<net::FetchResult> future, int timeoutMs) {
    if (!waitFor([&future] { return future.isFinished(); }, timeoutMs)) {
        throw std::runtime_error("the fetch did not finish in time");
    }
    return future.result();
}

}  // namespace tide::test
