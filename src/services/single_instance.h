// Single-instance guard and the second-launch hand-off (01 §7).
//
// The process that wins <dataDir>/tide.lock owns the data directory: Database::open() is only
// called while the lock is held (the header of storage/database.h restates that invariant), and
// the winner listens on a QLocalServer so a later launch can hand its deep link over instead of
// opening the WAL file a second time.
//
// The socket name is derived from the data directory, not from the application alone, so a test
// that points TIDE_DATA_DIR at a temporary directory never talks to — or collides with — a Tide
// the developer has open. The uid keeps two macOS users apart; the digest keeps two data
// directories apart; the fixed lengths keep the name inside the ~104-byte sun_path limit.
//
// The second process sends ACTIVATE, a tide:// URL or an .opml path and exits 0 whether or not
// the primary answered: 01 §7 prefers a silent no-op to a launch dialog when the primary is
// busy. A process that crashes leaves a lock file behind, which QLockFile reclaims because the
// PID recorded in it is gone (stale timeout 0).
#pragma once

#include <QString>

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

    // Closes the socket and removes the lock file, so the next launch — including the second
    // `--smoke` run in a row — starts unlocked (01 §7). The destructor calls it.
    void release();

    QString dataDir() const;
    QString lockPath() const;

    // tide-ipc-<uid>-<sha256(canonicalDataDir).left(12)>. The directory is created and resolved
    // with QFileInfo::canonicalFilePath() before it is hashed, so neither a missing directory nor
    // a symlinked one (/tmp -> /private/tmp) can give the two processes different names. See the
    // header comment for why both parts are there; tests/unit/test_log_redaction.cpp keeps the
    // name short enough for sun_path.
    static QString socketNameFor(const QString& dataDir);
    QString socketName() const;

    // Primary: where parsed requests go. Not owned; may be set before or after acquire(). A
    // guard without a router still parses and records (lastRequest()), which is what the
    // `--smoke` path and the headless tests need.
    void setRouter(NavigationRouter* router);

    // Secondary: hand `argument` to the primary, ACTIVATE when it is empty. Returns false when
    // the primary could not be reached inside the 2 s budget, or when the argument was not
    // written in full (a peer that closes early leaves bytes behind); the caller still exits 0.
    bool forward(const QString& argument) const;

    // Parses one launch argument and routes it. Returns false for an argument that is not a
    // recognised link. A socket message and a QFileOpenEvent both land here.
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
    std::optional<NavigationRequest> lastRequest_;
    bool holdsLock_ = false;
};

}  // namespace tide::services
