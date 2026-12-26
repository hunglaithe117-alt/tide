// Optional self-hosted sync: NullSyncBackend (default) and FreshRssSyncBackend (Google Reader
// API). Union-merges subscriptions, pushes local changes before pulling, stores auth token only in
// macOS Keychain.
#pragma once

#include <QFuture>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

#include <functional>
#include <memory>

#include "net/fetch_types.h"
#include "storage/repositories/sync_repository.h"

namespace tide::net {
class HttpFetcher;
}
namespace tide::platform {
class IKeychainBridge;
}
namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

class SettingsStore;

struct SyncRunResult {
    bool ok = false;
    int pushedChanges = 0;
    int remoteArticlesChanged = 0;
    bool subscriptionsChanged = false;
    QString error;
};

struct RemoteSyncSnapshot {
    bool ok = false;
    QString error;
    QVector<storage::SyncSubscription> subscriptions;
    QVector<storage::SyncItem> items;
    storage::SyncRemoteState state;
};

// What the settings screen shows about sync.
struct SyncStatus {
    bool connected = false;
    QString server;
    QString username;
    qint64 lastSuccess = 0;  // 0 = never.
    int pending = 0;         // Local changes the server has not accepted yet.
    QString lastError;
};

class ISyncBackend {
public:
    virtual ~ISyncBackend() = default;
    virtual QString id() const = 0;
    virtual bool isActive() const = 0;

    virtual QFuture<QString> pushBatch(const QVector<storage::SyncChange>& changes) = 0;
    virtual QFuture<RemoteSyncSnapshot> pullSnapshot() = 0;
};

class NullSyncBackend final : public ISyncBackend {
public:
    QString id() const override { return QStringLiteral("none"); }
    bool isActive() const override { return false; }
    QFuture<QString> pushBatch(const QVector<storage::SyncChange>&) override;
    QFuture<RemoteSyncSnapshot> pullSnapshot() override;
};

struct FreshRssConfig {
    QString serverUrl;
    QString username;
    QString authToken;  // Read from Keychain; never persisted in SQLite or logs.
    bool allowLocalhostForTests = false;
};

class FreshRssSyncBackend final : public ISyncBackend {
public:
    FreshRssSyncBackend(net::HttpFetcher& fetcher, FreshRssConfig config);

    QString id() const override { return QStringLiteral("freshrss"); }
    bool isActive() const override { return !config_.serverUrl.isEmpty(); }

    // Authenticates via /accounts/ClientLogin and returns the auth token (empty on failure).
    static QFuture<QPair<QString, QString>> login(net::HttpFetcher& fetcher,
                                                  const QString& serverUrl,
                                                  const QString& username, const QString& password,
                                                  bool allowLocalhost = false);

    QFuture<QString> pushBatch(const QVector<storage::SyncChange>& changes) override;
    QFuture<RemoteSyncSnapshot> pullSnapshot() override;

private:
    net::FetchRequest makeRequest(const QString& path, const QByteArray& method = "GET",
                                  const QByteArray& body = {}) const;

    net::HttpFetcher& fetcher_;
    FreshRssConfig config_;
};

class SyncService : public QObject {
    Q_OBJECT

public:
    static constexpr const char* kTokenKey = "sync.token";
    // Kept so that an expired token can be renewed without asking. Keychain only.
    static constexpr const char* kPasswordKey = "sync.password";
    // The longest wait between automatic attempts after repeated failures.
    static constexpr int kMaxBackoffMs = 6 * 60 * 60 * 1000;

    // Why Tide will not send a password or token to this address; empty when it will. Only https
    // is accepted, and http for an address on this Mac.
    static QString serverUrlProblem(const QString& serverUrl);

    SyncService(storage::StorageEngine& engine, net::HttpFetcher& fetcher, SettingsStore& settings,
                platform::IKeychainBridge* keychain, QObject* parent = nullptr);
    ~SyncService() override;

    void start();
    void stop();
    void setClock(std::function<qint64()> now) { now_ = std::move(now); }
    void setAllowLocalhostForTests(bool allow) { allowLocalhost_ = allow; }

    // Inject a custom backend for tests; null restores settings-driven selection.
    void setBackendOverride(std::shared_ptr<ISyncBackend> backend) {
        backendOverride_ = std::move(backend);
    }

    QFuture<SyncRunResult> syncNow();
    QFuture<SyncStatus> status();

    // The wait before the next automatic attempt, or 0 when none is scheduled.
    int scheduledDelayMs() const { return timer_.isActive() ? timer_.interval() : 0; }

    // Signs in, saves token to Keychain, configures settings for FreshRSS.
    QFuture<QString> connectFreshRss(const QString& serverUrl, const QString& username,
                                     const QString& password);

    // Switches back to "none", deletes Keychain token, and clears sync_dirty/sync_state.
    QFuture<bool> disconnectAndClean();

signals:
    void syncFinished(const SyncRunResult& result);

private:
    std::shared_ptr<ISyncBackend> currentBackend() const;
    QString accountName(const QString& backendId) const;
    bool allowsLocalhost() const;
    void scheduleTimer();
    // One push and pull; records nothing about the outcome.
    QFuture<SyncRunResult> runCycle(std::shared_ptr<ISyncBackend> backend);
    // Signs in again with the saved password. Yields the reason on failure.
    QFuture<QString> renewToken();

    storage::StorageEngine& engine_;
    net::HttpFetcher& fetcher_;
    SettingsStore& settings_;
    platform::IKeychainBridge* const keychain_;
    std::function<qint64()> now_;
    bool allowLocalhost_ = false;
    std::shared_ptr<ISyncBackend> backendOverride_;
    QTimer timer_;
    bool started_ = false;
    bool syncing_ = false;
    int failures_ = 0;      // Failed runs since the last success.
    int generation_ = 0;    // Changes on connect and disconnect; stale replies are dropped.
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace tide::services
