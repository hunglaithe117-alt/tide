// Single-instance guard and second-launch hand-off.
//
// The process that holds <dataDir>/tide.lock owns the data directory: Database::open() is only
// called while the lock is held. That process listens on a QLocalServer so a later launch can hand
// over its deep link instead of opening the WAL database a second time.
//
// The socket name is derived from the uid and the data directory, so two users, or a test using a
// temporary TIDE_DATA_DIR and a running Tide, never talk to each other. It is kept short to fit
// the ~104-byte sun_path limit.
//
// The second process sends ACTIVATE, a tide:// URL or an .opml path and exits 0 whether or not the
// primary answered: a silent no-op is preferred to an error dialog when the primary is busy. A
// lock file left by a crashed process is reclaimed because its recorded PID is gone.
#pragma once

#include <QJsonObject>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

#include "services/navigation_router.h"

class QLocalServer;
class QLockFile;

namespace tide::services {

class SingleInstanceGuard {
public:
    enum class Acquisition {
        Primary,    // this process holds the lock and hosts the IPC server
        Secondary,  // another process owns this data directory
        Failed,     // the lock or the socket could not be created
    };

    explicit SingleInstanceGuard(QString dataDir);
    ~SingleInstanceGuard();

    SingleInstanceGuard(const SingleInstanceGuard&) = delete;
    SingleInstanceGuard& operator=(const SingleInstanceGuard&) = delete;

    // Creates the data directory, takes the lock and starts listening. Idempotent: a guard that
    // already holds the lock reports Primary without touching the files again.
    Acquisition acquire();

    bool hasLock() const noexcept;
    bool isListening() const noexcept;

    // Closes the socket and removes the lock file, so the next launch starts unlocked. The
    // destructor calls it.
    void release();

    QString dataDir() const;
    QString lockPath() const;

    // tide-ipc-<uid>-<sha256(canonicalDataDir).left(12)>. The directory is created and resolved
    // before hashing, so neither a missing directory nor a symlinked one (/tmp -> /private/tmp) can
    // give the two processes different names.
    static QString socketNameFor(const QString& dataDir);
    QString socketName() const;

    // Primary: where parsed requests go. Not owned; may be set before or after acquire(). A
    // guard without a router still parses and records (lastRequest()), which is what the
    // `--smoke` path and the headless tests need.
    void setRouter(NavigationRouter* router);

    // Primary: optional request/response handler for `RPC:<json>\n` messages (used by
    // `Tide --native-host` when the GUI app already holds the lock). `respond` may be called
    // synchronously or later on the main thread.
    using RpcRespond = std::function<void(const QJsonObject& response)>;
    using RpcHandler = std::function<void(const QJsonObject& request, RpcRespond respond)>;
    void setRpcHandler(RpcHandler handler);

    // Secondary: send one `RPC:<json>\n` request to the primary and wait for its JSON line reply.
    bool sendRpc(const QJsonObject& request, QJsonObject* response, QString* error = nullptr,
                 int timeoutMs = 5000) const;

    // Secondary: hand `argument` to the primary, ACTIVATE when it is empty. Returns false when
    // the primary could not be reached inside the 2 s budget, or when the argument was not
    // written in full (a peer that closes early leaves bytes behind); the caller still exits 0.
    bool forward(const QString& argument) const;

    // Parses one launch argument and routes it. Returns false for an unrecognised argument.
    bool deliver(const QString& argument);

    // The most recent request the primary accepted; empty before the first one.
    const std::optional<NavigationRequest>& lastRequest() const noexcept;

private:
    void acceptPendingConnections();

    QString dataDir_;
    QString lockPath_;
    std::unique_ptr<QLockFile> lock_;
    std::unique_ptr<QLocalServer> server_;
    NavigationRouter* router_ = nullptr;
    RpcHandler rpcHandler_;
    std::optional<NavigationRequest> lastRequest_;
    bool holdsLock_ = false;
};

}  // namespace tide::services
