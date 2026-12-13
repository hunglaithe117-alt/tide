#include "services/single_instance.h"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>

#include <unistd.h>

#include <chrono>
#include <memory>

#include "core/log.h"

namespace tide::services {
namespace {

// 01 §7 — a busy primary must not make the second launch hang; it is a no-op after this.
constexpr int kForwardTimeoutMs = 2000;
constexpr qsizetype kSocketDigestLength = 12;

// The longest legitimate invocation is a deep link or a Finder-supplied .opml path; 8 KB covers
// both with room to spare. A peer that sends more without a newline is not a launch argument, and
// its buffer is dropped rather than grown (01 §7).
constexpr qsizetype kMaxInvocationBytes = 8 * 1024;

// QLockFile's socket names live under /tmp on Unix; 104 bytes is the macOS sun_path budget the
// task names, and this name stays far below it.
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
    // 01 §7 — stale timeout 0: a lock whose recorded PID no longer exists is reclaimed, and a
    // live one never is (a wall-clock timeout would steal the lock from a paused process).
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
    // waitForBytesWritten() reports success for a partial write, so the buffer is drained until
    // it is empty or a wait times out before this counts as a delivered hand-off (01 §7).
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
        // The argument itself is not logged: it can carry a subscribe URL, and a URL that never
        // passed redactUrlForLog() must not reach a sink (01 §6).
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
    while (QLocalSocket* socket = server_->nextPendingConnection()) {
        auto incoming = std::make_shared<Incoming>();
        QObject::connect(socket, &QLocalSocket::readyRead, socket,
                         [this, socket, incoming] {
                             if (incoming->delivered) return;
                             // 01 §7 — one bounded line per connection: a peer that never
                             // terminates its line must not grow this buffer without bound, and
                             // a peer that writes everything at once must not be drained into it
                             // before the limit is checked.
                             const qsizetype room =
                                 kMaxInvocationBytes + 1 - incoming->buffer.size();
                             if (room > 0) {
                                 incoming->buffer.append(socket->read(room));
                             }
                             const qsizetype newline = incoming->buffer.indexOf('\n');
                             const qsizetype received =
                                 newline < 0 ? incoming->buffer.size() : newline;
                             if (received > kMaxInvocationBytes) {
                                 core::Logger::get("app")->warn(
                                     "single-instance: dropping a {} byte launch argument; the "
                                     "limit is {}",
                                     static_cast<int>(received),
                                     static_cast<int>(kMaxInvocationBytes));
                                 incoming->delivered = true;
                                 socket->abort();
                                 return;
                             }
                             if (newline < 0) return;
                             incoming->delivered = true;
                             const QByteArray line = incoming->buffer.left(newline);
                             deliver(QString::fromUtf8(line));
                             socket->disconnectFromServer();
                         });
        QObject::connect(socket, &QLocalSocket::disconnected, socket,
                         [this, socket, incoming] {
                             if (!incoming->delivered) {
                                 incoming->delivered = true;
                                 if (incoming->buffer.size() > kMaxInvocationBytes) {
                                     core::Logger::get("app")->warn(
                                         "single-instance: discarding an oversized launch "
                                         "argument ({} bytes)",
                                         static_cast<int>(incoming->buffer.size()));
                                 } else {
                                     const QString argument =
                                         QString::fromUtf8(incoming->buffer).trimmed();
                                     if (!argument.isEmpty()) deliver(argument);
                                 }
                             }
                             socket->deleteLater();
                         });
    }
}

}  // namespace tide::services
