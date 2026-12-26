#include "services/single_instance.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QPointer>

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>

#include "core/log.h"

namespace tide::services {
namespace {

// A busy primary must not make the second launch hang; give up after this.
constexpr int kForwardTimeoutMs = 2000;
constexpr qsizetype kSocketDigestLength = 12;

// 8 KB is ample for a deep link or an .opml path. A peer that sends more without a newline is
// not a launch argument, and its buffer is dropped rather than grown.
constexpr qsizetype kMaxInvocationBytes = 8 * 1024;
constexpr qsizetype kMaxRpcBytes = 64 * 1024;
constexpr const char* kRpcPrefix = "RPC:";

// macOS limit for sun_path; the socket name stays far below it.
constexpr qsizetype kSocketNameLimit = 104;

QString canonicalDataDir(const QString& dataDir) {
    const QString absolute = QDir(dataDir).absolutePath();
    // Create the directory before resolving it: canonicalFilePath() is empty for a path that
    // does not exist, and a data dir reached through a symlink (/tmp -> /private/tmp) must hash
    // to the same socket name whether or not mkpath() has already run in this process.
    if (!QDir().mkpath(absolute)) return absolute;
    const QString canonical = QFileInfo(absolute).canonicalFilePath();
    return canonical.isEmpty() ? absolute : canonical;
}

// One message per connection: a single line, or whatever arrived before the peer disconnected.
struct Incoming {
    QByteArray buffer;
    bool delivered = false;
};

}  // namespace

SingleInstanceGuard::SingleInstanceGuard(QString dataDir) {
    dataDir_ = QDir::cleanPath(dataDir);
    lockPath_ = QDir(dataDir_).filePath(QStringLiteral("tide.lock"));
}

SingleInstanceGuard::~SingleInstanceGuard() {
    release();
}

QString SingleInstanceGuard::socketNameFor(const QString& dataDir) {
    const QByteArray digest =
        QCryptographicHash::hash(canonicalDataDir(dataDir).toUtf8(), QCryptographicHash::Sha256)
            .toHex()
            .left(kSocketDigestLength);
    return QStringLiteral("tide-ipc-%1-%2")
        .arg(QString::number(::getuid()), QString::fromLatin1(digest));
}

QString SingleInstanceGuard::socketName() const {
    return socketNameFor(dataDir_);
}

SingleInstanceGuard::Acquisition SingleInstanceGuard::acquire() {
    if (holdsLock_) return Acquisition::Primary;
    const auto log = core::Logger::get("app");

    if (!QDir().mkpath(dataDir_)) {
        log->error("single-instance: cannot create data directory {}", dataDir_.toStdString());
        return Acquisition::Failed;
    }

    lock_ = std::make_unique<QLockFile>(lockPath_);
    // Stale timeout 0: a lock whose recorded PID no longer exists is reclaimed, and a live one
    // never is (a wall-clock timeout would steal the lock from a paused process).
    lock_->setStaleLockTime(std::chrono::milliseconds::zero());
    if (!lock_->tryLock()) {
        if (lock_->error() == QLockFile::LockFailedError) {
            log->info("single-instance: {} is held by a running instance",
                      lockPath_.toStdString());
            lock_.reset();
            return Acquisition::Secondary;
        }
        log->error("single-instance: cannot lock {} (error {})", lockPath_.toStdString(),
                   static_cast<int>(lock_->error()));
        lock_.reset();
        return Acquisition::Failed;
    }
    holdsLock_ = true;

    const QString name = socketName();
    server_ = std::make_unique<QLocalServer>();
    if (!server_->listen(name)) {
        // Holding the lock means no other live server can own this name; what is left is a
        // socket file from a crash, and removing it is safe.
        log->warn("single-instance: removing a stale IPC socket for {}", name.toStdString());
        QLocalServer::removeServer(name);
        if (!server_->listen(name)) {
            log->error("single-instance: cannot listen on {} ({})", name.toStdString(),
                       server_->errorString().toStdString());
            release();
            return Acquisition::Failed;
        }
    }
    QObject::connect(server_.get(), &QLocalServer::newConnection, server_.get(),
                     [this] { acceptPendingConnections(); });

    if (name.size() > kSocketNameLimit) {
        log->warn("single-instance: IPC socket name is {} bytes; the macOS limit is {}",
                  static_cast<int>(name.size()), static_cast<int>(kSocketNameLimit));
    }
    log->info("single-instance: primary instance on {} (socket {}, name length {})",
              dataDir_.toStdString(), name.toStdString(), static_cast<int>(name.size()));
    return Acquisition::Primary;
}

bool SingleInstanceGuard::hasLock() const noexcept {
    return holdsLock_;
}

bool SingleInstanceGuard::isListening() const noexcept {
    return server_ != nullptr && server_->isListening();
}

void SingleInstanceGuard::release() {
    if (server_ != nullptr) {
        server_->close();
        server_.reset();
    }
    if (lock_ != nullptr) {
        if (holdsLock_) lock_->unlock();  // Removes <dataDir>/tide.lock.
        lock_.reset();
    }
    holdsLock_ = false;
}

QString SingleInstanceGuard::dataDir() const {
    return dataDir_;
}

QString SingleInstanceGuard::lockPath() const {
    return lockPath_;
}

void SingleInstanceGuard::setRouter(NavigationRouter* router) {
    router_ = router;
}

void SingleInstanceGuard::setRpcHandler(RpcHandler handler) {
    rpcHandler_ = std::move(handler);
}

bool SingleInstanceGuard::sendRpc(const QJsonObject& request, QJsonObject* response, QString* error,
                                  int timeoutMs) const {
    const QByteArray body = QJsonDocument(request).toJson(QJsonDocument::Compact);
    const QByteArray payload = QByteArray(kRpcPrefix) + body + '\n';
    if (payload.size() > kMaxRpcBytes + 1) {
        if (error != nullptr) *error = QStringLiteral("RPC request exceeds size limit");
        return false;
    }

    QLocalSocket socket;
    socket.connectToServer(socketName());
    if (!socket.waitForConnected(timeoutMs)) {
        if (error != nullptr) *error = QStringLiteral("Failed to connect to running Tide app");
        return false;
    }
    if (socket.write(payload) != payload.size()) {
        if (error != nullptr) *error = QStringLiteral("Failed to write RPC request");
        return false;
    }
    QElapsedTimer timer;
    timer.start();
    while (socket.bytesToWrite() > 0) {
        const int remaining = timeoutMs - static_cast<int>(timer.elapsed());
        if (remaining <= 0 || !socket.waitForBytesWritten(remaining)) {
            if (error != nullptr) *error = QStringLiteral("Timed out sending RPC request");
            socket.abort();
            return false;
        }
    }

    QByteArray replyBuf;
    while (true) {
        const qsizetype newline = replyBuf.indexOf('\n');
        if (newline >= 0) {
            replyBuf = replyBuf.left(newline);
            break;
        }
        if (replyBuf.size() > (1024 * 1024) + 1) {
            if (error != nullptr) *error = QStringLiteral("RPC response exceeded size limit");
            socket.abort();
            return false;
        }
        const int remaining = timeoutMs - static_cast<int>(timer.elapsed());
        if (remaining <= 0) {
            if (error != nullptr) *error = QStringLiteral("Timed out waiting for RPC response");
            socket.abort();
            return false;
        }
        if (socket.bytesAvailable() == 0 && !socket.waitForReadyRead(remaining)) {
            if (replyBuf.isEmpty()) {
                if (error != nullptr) {
                    *error = QStringLiteral("Running Tide app closed connection without replying");
                }
                return false;
            }
            break;
        }
        replyBuf.append(socket.readAll());
    }

    socket.disconnectFromServer();
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(replyBuf.trimmed(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error != nullptr) {
            *error = QStringLiteral("Invalid JSON RPC response from Tide app");
        }
        return false;
    }
    if (response != nullptr) *response = doc.object();
    return true;
}

bool SingleInstanceGuard::forward(const QString& argument) const {
    const QString message =
        argument.trimmed().isEmpty() ? QStringLiteral("ACTIVATE") : argument;
    const auto log = core::Logger::get("app");

    QLocalSocket socket;
    socket.connectToServer(socketName());
    if (!socket.waitForConnected(kForwardTimeoutMs)) {
        log->warn("single-instance: the primary did not accept the connection within {} ms",
                  kForwardTimeoutMs);
        return false;
    }

    const QByteArray payload = message.toUtf8() + '\n';
    if (socket.write(payload) != payload.size()) {
        log->warn("single-instance: writing the launch argument failed");
        return false;
    }
    // write() only fills Qt's buffer. A peer that closes early leaves bytes behind, and a single
    // waitForBytesWritten() reports success for a partial write, so drain the buffer until it is
    // empty or a wait times out before counting this as delivered.
    bool flushed = true;
    while (socket.bytesToWrite() > 0) {
        if (!socket.waitForBytesWritten(kForwardTimeoutMs)) {
            flushed = false;
            break;
        }
    }
    if (!flushed) {
        log->warn("single-instance: the launch argument was not fully written within {} ms",
                  kForwardTimeoutMs);
        socket.abort();
        return false;
    }
    socket.disconnectFromServer();
    return true;
}

bool SingleInstanceGuard::deliver(const QString& argument) {
    const auto log = core::Logger::get("app");
    const std::optional<NavigationRequest> request = parseNavigationArgument(argument);
    if (!request.has_value()) {
        // The argument is not logged: it can carry a subscribe URL, and an unredacted URL must not
        // reach a log.
        log->warn("single-instance: ignoring an unrecognised launch argument");
        return false;
    }

    lastRequest_ = request;
    log->info("single-instance: routing a {} request", navigationKindName(request->kind));
    if (router_ != nullptr) router_->navigate(*request);
    return true;
}

const std::optional<NavigationRequest>& SingleInstanceGuard::lastRequest() const noexcept {
    return lastRequest_;
}

void SingleInstanceGuard::acceptPendingConnections() {
    const auto dispatchLine = [this](QLocalSocket* socket, const QByteArray& line) {
        if (line.startsWith(kRpcPrefix)) {
            const QPointer<QLocalSocket> weakSocket(socket);
            const auto sendJson = [weakSocket](const QJsonObject& reply) {
                if (weakSocket == nullptr) return;
                if (weakSocket->state() != QLocalSocket::ConnectedState) return;
                const QByteArray bytes = QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n';
                weakSocket->write(bytes);
                weakSocket->flush();
                weakSocket->disconnectFromServer();
            };
            QJsonParseError parseError{};
            const QJsonDocument doc =
                QJsonDocument::fromJson(line.mid(static_cast<qsizetype>(std::strlen(kRpcPrefix))),
                                        &parseError);
            if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
                sendJson(QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("error"), QStringLiteral("Invalid JSON RPC request")},
                });
                return;
            }
            if (!rpcHandler_) {
                sendJson(QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("error"), QStringLiteral("RPC handler unavailable")},
                });
                return;
            }
            rpcHandler_(doc.object(), sendJson);
            return;
        }
        deliver(QString::fromUtf8(line));
        socket->disconnectFromServer();
    };

    while (QLocalSocket* socket = server_->nextPendingConnection()) {
        auto incoming = std::make_shared<Incoming>();
        QObject::connect(socket, &QLocalSocket::readyRead, socket,
                         [socket, incoming, dispatchLine] {
                             if (incoming->delivered) return;
                             // Peek up to the 4-byte "RPC:" prefix first so non-RPC launch
                             // arguments are strictly bounded to kMaxInvocationBytes (8 KB) and
                             // never buffered up to kMaxRpcBytes (64 KB).
                             const qsizetype prefixLen =
                                 static_cast<qsizetype>(std::strlen(kRpcPrefix));
                             while (socket->bytesAvailable() > 0 && !incoming->delivered) {
                                 if (incoming->buffer.size() < prefixLen) {
                                     incoming->buffer.append(
                                         socket->read(prefixLen - incoming->buffer.size()));
                                 } else {
                                     const bool isRpc = incoming->buffer.startsWith(kRpcPrefix);
                                     const qsizetype activeLimit =
                                         isRpc ? kMaxRpcBytes : kMaxInvocationBytes;
                                     const qsizetype room =
                                         activeLimit + 1 - incoming->buffer.size();
                                     if (room > 0) {
                                         incoming->buffer.append(socket->read(room));
                                     }
                                 }
                                 const bool definitelyRpc = incoming->buffer.startsWith(kRpcPrefix);
                                 const qsizetype activeLimit =
                                     definitelyRpc ? kMaxRpcBytes : kMaxInvocationBytes;
                                 const qsizetype newline = incoming->buffer.indexOf('\n');
                                 const qsizetype received =
                                     newline < 0 ? incoming->buffer.size() : newline;
                                 if (received > activeLimit) {
                                     core::Logger::get("app")->warn(
                                         "single-instance: dropping a {} byte launch argument; the "
                                         "limit is {}",
                                         static_cast<int>(received),
                                         static_cast<int>(activeLimit));
                                     incoming->delivered = true;
                                     socket->abort();
                                     return;
                                 }
                                 if (newline >= 0) {
                                     incoming->delivered = true;
                                     const QByteArray line = incoming->buffer.left(newline);
                                     dispatchLine(socket, line);
                                     return;
                                 }
                             }
                         });
        QObject::connect(socket, &QLocalSocket::disconnected, socket,
                         [this, socket, incoming] {
                             if (!incoming->delivered) {
                                 incoming->delivered = true;
                                 const bool definitelyRpc = incoming->buffer.startsWith(kRpcPrefix);
                                 const qsizetype activeLimit =
                                     definitelyRpc ? kMaxRpcBytes : kMaxInvocationBytes;
                                 if (incoming->buffer.size() > activeLimit) {
                                     core::Logger::get("app")->warn(
                                         "single-instance: discarding an oversized launch "
                                         "argument ({} bytes)",
                                         static_cast<int>(incoming->buffer.size()));
                                 } else {
                                     const QString argument =
                                         QString::fromUtf8(incoming->buffer).trimmed();
                                     if (!argument.isEmpty() && !definitelyRpc) deliver(argument);
                                 }
                             }
                             socket->deleteLater();
                         });
    }
}

}  // namespace tide::services
