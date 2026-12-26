#include "services/sync_service.h"

#include <QDateTime>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPromise>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>

#include "core/log.h"
#include "net/http_fetcher.h"
#include "platform/interfaces/keychain_bridge.h"
#include "services/settings_store.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

const QString kReadTag = QStringLiteral("user/-/state/com.google/read");
const QString kStarredTag = QStringLiteral("user/-/state/com.google/starred");

QString baseWithoutTrailingSlash(QString url) {
    while (url.endsWith(QLatin1Char('/'))) url.chop(1);
    return url;
}

// The id lists give an item as a decimal number, the item contents in the long "tag:" form. Without
// one spelling for both, every linked article would look absent from the unread list.
QString longItemId(const QString& id) {
    bool number = false;
    const qint64 value = id.toLongLong(&number);
    if (!number) return id;
    return QStringLiteral("tag:google.com,2005:reader/item/%1")
        .arg(static_cast<quint64>(value), 16, 16, QLatin1Char('0'));
}

bool isLoopbackName(QString host) {
    host = host.toLower();
    while (host.endsWith(QLatin1Char('.'))) host.chop(1);
    if (host == QLatin1String("localhost") || host.endsWith(QLatin1String(".localhost"))) {
        return true;
    }
    QHostAddress address;
    return address.setAddress(host) && address.isLoopback();
}

bool isSuccess(const net::FetchResult& res) {
    return res.status == net::FetchStatus::Ok && res.httpStatus >= 200 && res.httpStatus < 300;
}

bool isUnauthorized(const QString& error) {
    return error.startsWith(QLatin1String("Unauthorized"));
}

template <typename T>
QFuture<T> readyFuture(T value) {
    QPromise<T> p;
    p.start();
    p.addResult(std::move(value));
    p.finish();
    return p.future();
}

}  // namespace

// ---- NullSyncBackend

QFuture<QString> NullSyncBackend::pushBatch(const QVector<storage::SyncChange>&) {
    return readyFuture(QString());
}

QFuture<RemoteSyncSnapshot> NullSyncBackend::pullSnapshot() {
    RemoteSyncSnapshot snap;
    snap.ok = true;
    return readyFuture(std::move(snap));
}

// ---- FreshRssSyncBackend

FreshRssSyncBackend::FreshRssSyncBackend(net::HttpFetcher& fetcher, FreshRssConfig config)
    : fetcher_(fetcher), config_(std::move(config)) {}

net::FetchRequest FreshRssSyncBackend::makeRequest(const QString& path, const QByteArray& method,
                                                   const QByteArray& body) const {
    net::FetchRequest req;
    req.lane = net::FetchLane::Background;
    req.kind = FetchKind::Sync;
    req.url = QUrl(baseWithoutTrailingSlash(config_.serverUrl) + path);
    req.method = method;
    req.postBody = body;
    req.maxRedirects = 2;
    req.hardTimeoutMs = 30'000;
    // FetchKind::Sync must not set allowLocalhost (03 §2): test fixtures use
    // FetcherOptions::allowLoopbackForTests and LAN servers use network.allow_local_feeds.
    req.allowLocalhost = false;
    if (!config_.authToken.isEmpty()) {
        req.extraHeaders.emplaceBack(QByteArrayLiteral("Authorization"),
                                     QByteArrayLiteral("GoogleLogin auth=")
                                         + config_.authToken.toUtf8());
    }
    if (method == "POST") {
        req.extraHeaders.emplaceBack(QByteArrayLiteral("Content-Type"),
                                     QByteArrayLiteral("application/x-www-form-urlencoded"));
    }
    return req;
}

QFuture<QPair<QString, QString>> FreshRssSyncBackend::login(net::HttpFetcher& fetcher,
                                                            const QString& serverUrl,
                                                            const QString& username,
                                                            const QString& password,
                                                            bool /*allowLocalhost*/) {
    QUrlQuery form;
    form.addQueryItem(QStringLiteral("Email"), username);
    form.addQueryItem(QStringLiteral("Passwd"), password);

    net::FetchRequest req;
    req.lane = net::FetchLane::Interactive;
    req.kind = FetchKind::Sync;
    req.url = QUrl(baseWithoutTrailingSlash(serverUrl) + QStringLiteral("/accounts/ClientLogin"));
    req.method = QByteArrayLiteral("POST");
    req.postBody = form.toString(QUrl::FullyEncoded).toUtf8();
    req.extraHeaders.emplaceBack(QByteArrayLiteral("Content-Type"),
                                 QByteArrayLiteral("application/x-www-form-urlencoded"));
    req.maxRedirects = 0;
    // FetchKind::Sync must not set allowLocalhost (03 §2); see makeRequest().
    req.allowLocalhost = false;

    return fetcher.fetch(std::move(req))
        .then([](const net::FetchResult& res) -> QPair<QString, QString> {
            if (!isSuccess(res)) {
                if (res.httpStatus == 401 || res.httpStatus == 403) {
                    return {{}, QStringLiteral("Invalid FreshRSS username or password.")};
                }
                if (res.httpStatus == 0 && !res.errorMessage.isEmpty()) {
                    return {{}, QStringLiteral("FreshRSS login failed: %1.").arg(res.errorMessage)};
                }
                return {{},
                        QStringLiteral("FreshRSS login failed (HTTP %1).").arg(res.httpStatus)};
            }
            const QString text = QString::fromUtf8(res.body ? *res.body : QByteArray());
            for (const QString& line : text.split(QLatin1Char('\n'))) {
                if (line.startsWith(QLatin1String("Auth="))) {
                    const QString token = line.mid(5).trimmed();
                    if (!token.isEmpty()) return {token, {}};
                }
            }
            return {{}, QStringLiteral("FreshRSS login response contained no auth token.")};
        });
}

QFuture<QString> FreshRssSyncBackend::pushBatch(const QVector<storage::SyncChange>& changes) {
    if (changes.isEmpty()) return readyFuture(QString());

    const storage::SyncOp op = changes.first().op;
    if (op == storage::SyncOp::Subscribe || op == storage::SyncOp::Unsubscribe
        || op == storage::SyncOp::Folder) {
        auto promise = std::make_shared<QPromise<QString>>();
        promise->start();
        QFuture<QString> out = promise->future();

        // Push every feed mutation in order; stop at the first failure.
        auto step = std::make_shared<std::function<void(qsizetype)>>();
        *step = [this, changes, promise, step](qsizetype idx) {
            if (idx >= changes.size()) {
                promise->addResult(QString());
                promise->finish();
                *step = nullptr;
                return;
            }
            const storage::SyncChange& c = changes.at(idx);
            QUrlQuery form;
            const QString streamId =
                c.streamId.isEmpty() ? (QStringLiteral("feed/") + c.feedUrl) : c.streamId;
            form.addQueryItem(QStringLiteral("s"), streamId);
            if (c.op == storage::SyncOp::Subscribe) {
                form.addQueryItem(QStringLiteral("ac"), QStringLiteral("subscribe"));
                if (!c.title.isEmpty()) form.addQueryItem(QStringLiteral("t"), c.title);
                if (!c.label.isEmpty()) {
                    form.addQueryItem(QStringLiteral("a"),
                                      QStringLiteral("user/-/label/") + c.label);
                }
            } else if (c.op == storage::SyncOp::Unsubscribe) {
                form.addQueryItem(QStringLiteral("ac"), QStringLiteral("unsubscribe"));
            } else {
                form.addQueryItem(QStringLiteral("ac"), QStringLiteral("edit"));
                if (!c.oldLabel.isEmpty()) {
                    form.addQueryItem(QStringLiteral("r"),
                                      QStringLiteral("user/-/label/") + c.oldLabel);
                }
                if (!c.label.isEmpty()) {
                    form.addQueryItem(QStringLiteral("a"),
                                      QStringLiteral("user/-/label/") + c.label);
                }
            }
            fetcher_
                .fetch(makeRequest(QStringLiteral("/reader/api/0/subscription/edit"), "POST",
                                   form.toString(QUrl::FullyEncoded).toUtf8()))
                .then([idx, promise, step](const net::FetchResult& res) {
                    if (res.status == net::FetchStatus::Ok && res.httpStatus >= 200
                        && res.httpStatus < 300) {
                        (*step)(idx + 1);
                        return;
                    }
                    const QString err =
                        (res.httpStatus == 401 || res.httpStatus == 403)
                            ? QStringLiteral("Unauthorized (HTTP %1).").arg(res.httpStatus)
                            : QStringLiteral("Subscription push failed (HTTP %1).")
                                  .arg(res.httpStatus);
                    promise->addResult(err);
                    promise->finish();
                    *step = nullptr;
                });
        };
        (*step)(0);
        return out;
    }

    // Article state edit-tag batch.
    QUrlQuery form;
    int itemCount = 0;
    for (const storage::SyncChange& c : changes) {
        if (!c.remoteId.isEmpty()) {
            form.addQueryItem(QStringLiteral("i"), c.remoteId);
            ++itemCount;
        }
    }
    if (itemCount == 0) return readyFuture(QString());
    switch (op) {
        case storage::SyncOp::Read: form.addQueryItem(QStringLiteral("a"), kReadTag); break;
        case storage::SyncOp::Unread: form.addQueryItem(QStringLiteral("r"), kReadTag); break;
        case storage::SyncOp::Star: form.addQueryItem(QStringLiteral("a"), kStarredTag); break;
        case storage::SyncOp::Unstar: form.addQueryItem(QStringLiteral("r"), kStarredTag); break;
        default: break;
    }

    return fetcher_
        .fetch(makeRequest(QStringLiteral("/reader/api/0/edit-tag"), "POST",
                           form.toString(QUrl::FullyEncoded).toUtf8()))
        .then([](const net::FetchResult& res) -> QString {
            if (res.status == net::FetchStatus::Ok && res.httpStatus >= 200
                && res.httpStatus < 300) {
                return {};
            }
            if (res.httpStatus == 401 || res.httpStatus == 403) {
                return QStringLiteral("Unauthorized (HTTP %1).").arg(res.httpStatus);
            }
            return QStringLiteral("Article state push failed (HTTP %1).").arg(res.httpStatus);
        });
}

QFuture<RemoteSyncSnapshot> FreshRssSyncBackend::pullSnapshot() {
    auto subsFuture =
        fetcher_.fetch(makeRequest(QStringLiteral("/reader/api/0/subscription/list?output=json")));
    auto unreadFuture = fetcher_.fetch(makeRequest(
        QStringLiteral("/reader/api/0/stream/items/ids?output=json&s=user/-/state/com.google/"
                       "reading-list&xt=user/-/state/com.google/read&n=1000")));
    auto starredFuture = fetcher_.fetch(makeRequest(QStringLiteral(
        "/reader/api/0/stream/items/ids?output=json&s=user/-/state/com.google/starred&n=1000")));
    auto contentsFuture = fetcher_.fetch(makeRequest(QStringLiteral(
        "/reader/api/0/stream/contents/user/-/state/com.google/reading-list?output=json&n=200")));

    return subsFuture
        .then([unreadFuture, starredFuture,
               contentsFuture](const net::FetchResult& subsRes) mutable {
            return unreadFuture.then(
                [subsRes, starredFuture, contentsFuture](const net::FetchResult& unreadRes) mutable {
                    return starredFuture.then([subsRes, unreadRes, contentsFuture](
                                                  const net::FetchResult& starredRes) mutable {
                        return contentsFuture.then([subsRes, unreadRes, starredRes](
                                                       const net::FetchResult& contentsRes) {
                            RemoteSyncSnapshot snap;
                            auto httpFailure = [](const net::FetchResult& res,
                                                  const char* endpoint) -> QString {
                                if (res.status == net::FetchStatus::Ok && res.httpStatus >= 200
                                    && res.httpStatus < 300) {
                                    return {};
                                }
                                if (res.httpStatus == 401 || res.httpStatus == 403) {
                                    return QStringLiteral("Unauthorized (HTTP %1).")
                                        .arg(res.httpStatus);
                                }
                                return QStringLiteral("Failed to fetch %1 (HTTP %2)")
                                    .arg(QLatin1String(endpoint))
                                    .arg(res.httpStatus);
                            };

                            if (const QString err = httpFailure(subsRes, "subscriptions");
                                !err.isEmpty()) {
                                snap.error = err;
                                return snap;
                            }
                            if (const QString err = httpFailure(unreadRes, "unread ids");
                                !err.isEmpty()) {
                                snap.error = err;
                                return snap;
                            }
                            if (const QString err = httpFailure(starredRes, "starred ids");
                                !err.isEmpty()) {
                                snap.error = err;
                                return snap;
                            }
                            if (const QString err = httpFailure(contentsRes, "reading list");
                                !err.isEmpty()) {
                                snap.error = err;
                                return snap;
                            }
                            // A 200 page from something that is not a FreshRSS server must not
                            // read as "nothing is unread".
                            const auto reply = [](const net::FetchResult& res, const char* list,
                                                  QJsonObject* out) {
                                const QJsonDocument doc = QJsonDocument::fromJson(
                                    res.body ? *res.body : QByteArray());
                                *out = doc.object();
                                return doc.isObject()
                                       && (out->isEmpty()
                                           || out->value(QLatin1String(list)).isArray());
                            };
                            QJsonObject subsObject;
                            QJsonObject unreadObject;
                            QJsonObject starredObject;
                            QJsonObject contentsObject;
                            if (!reply(subsRes, "subscriptions", &subsObject)
                                || !reply(unreadRes, "itemRefs", &unreadObject)
                                || !reply(starredRes, "itemRefs", &starredObject)
                                || !reply(contentsRes, "items", &contentsObject)) {
                                snap.error = QStringLiteral(
                                    "The server's answer is not a FreshRSS reply. Check the "
                                    "server URL.");
                                return snap;
                            }
                            for (const QJsonValue& v :
                                 subsObject.value(QLatin1String("subscriptions")).toArray()) {
                                const QJsonObject obj = v.toObject();
                                storage::SyncSubscription s;
                                s.streamId = obj.value(QLatin1String("id")).toString();
                                s.url = obj.value(QLatin1String("url")).toString();
                                s.title = obj.value(QLatin1String("title")).toString();
                                s.siteUrl = obj.value(QLatin1String("htmlUrl")).toString();
                                const QJsonArray cats = obj.value(QLatin1String("categories")).toArray();
                                if (!cats.isEmpty()) {
                                    s.label = cats.first().toObject().value(QLatin1String("label")).toString();
                                }
                                if (!s.url.isEmpty()) snap.subscriptions.append(std::move(s));
                            }

                            auto parseIds = [](const QJsonObject& obj, QSet<QString>* out,
                                               bool* complete) {
                                for (const QJsonValue& ref :
                                     obj.value(QLatin1String("itemRefs")).toArray()) {
                                    const QString id =
                                        ref.toObject().value(QLatin1String("id")).toString();
                                    if (!id.isEmpty()) out->insert(longItemId(id));
                                }
                                *complete =
                                    !obj.contains(QLatin1String("continuation"))
                                    || obj.value(QLatin1String("continuation")).toString().isEmpty();
                            };
                            parseIds(unreadObject, &snap.state.unread, &snap.state.unreadComplete);
                            parseIds(starredObject, &snap.state.starred,
                                     &snap.state.starredComplete);

                            for (const QJsonValue& v :
                                 contentsObject.value(QLatin1String("items")).toArray()) {
                                const QJsonObject itemObj = v.toObject();
                                storage::SyncItem item;
                                item.remoteId =
                                    longItemId(itemObj.value(QLatin1String("id")).toString());
                                item.title = itemObj.value(QLatin1String("title")).toString();
                                item.streamId = itemObj.value(QLatin1String("origin"))
                                                    .toObject()
                                                    .value(QLatin1String("streamId"))
                                                    .toString();
                                const QJsonArray canonical =
                                    itemObj.value(QLatin1String("canonical")).toArray();
                                if (!canonical.isEmpty()) {
                                    item.url = canonical.first()
                                                   .toObject()
                                                   .value(QLatin1String("href"))
                                                   .toString();
                                }
                                if (!item.remoteId.isEmpty()) snap.items.append(std::move(item));
                            }

                            snap.ok = true;
                            return snap;
                        });
                    });
                });
        })
        .unwrap();
}

// ---- SyncService

SyncService::SyncService(storage::StorageEngine& engine, net::HttpFetcher& fetcher,
                         SettingsStore& settings, platform::IKeychainBridge* keychain,
                         QObject* parent)
    : QObject(parent),
      engine_(engine),
      fetcher_(fetcher),
      settings_(settings),
      keychain_(keychain),
      now_([] { return QDateTime::currentSecsSinceEpoch(); }) {
    connect(&timer_, &QTimer::timeout, this, [this] { syncNow(); });
    connect(&settings_, &SettingsStore::settingChanged, this, [this](const QString& key) {
        if (key == QLatin1String("sync.backend") || key == QLatin1String("sync.interval_min")) {
            scheduleTimer();
        }
    });
}

SyncService::~SyncService() {
    *alive_ = false;
    stop();
}

void SyncService::start() {
    started_ = true;
    scheduleTimer();
}

void SyncService::stop() {
    started_ = false;
    timer_.stop();
}

void SyncService::scheduleTimer() {
    if (!started_) return;
    const auto backend = currentBackend();
    if (!backend || !backend->isActive()) {
        timer_.stop();
        return;
    }
    const int mins =
        std::clamp(settings_.value(QStringLiteral("sync.interval_min")).toInt(), 5, 1440);
    const qint64 usual = mins * 60'000LL;
    const qint64 longest = std::max<qint64>(usual, kMaxBackoffMs);
    qint64 delay = usual;
    for (int i = 0; i < failures_ && delay < longest; ++i) delay *= 2;
    timer_.start(static_cast<int>(std::min(delay, longest)));
}

bool SyncService::allowsLocalhost() const {
    return allowLocalhost_
           || settings_.value(QStringLiteral("network.allow_local_feeds")).toBool();
}

std::shared_ptr<ISyncBackend> SyncService::currentBackend() const {
    if (backendOverride_) return backendOverride_;
    const QString kind = settings_.value(QStringLiteral("sync.backend")).toString();
    if (kind != QLatin1String("freshrss")) return std::make_shared<NullSyncBackend>();

    FreshRssConfig cfg;
    cfg.serverUrl = settings_.value(QStringLiteral("sync.server_url")).toString().trimmed();
    cfg.username = settings_.value(QStringLiteral("sync.username")).toString().trimmed();
    cfg.allowLocalhostForTests = allowsLocalhost();
    if (keychain_ != nullptr) {
        QString ignored;
        cfg.authToken = keychain_->getSecret(QLatin1String(kTokenKey), &ignored).value_or(QString());
    }
    return std::make_shared<FreshRssSyncBackend>(fetcher_, std::move(cfg));
}

QString SyncService::serverUrlProblem(const QString& serverUrl) {
    const QUrl url(serverUrl.trimmed());
    const QString scheme = url.scheme().toLower();
    const bool secure = scheme == QLatin1String("https");
    if (!url.isValid() || url.host().isEmpty() || (!secure && scheme != QLatin1String("http"))) {
        return tr("Enter the full server address, starting with https://.");
    }
    // The address is stored in the database, which must hold no secret.
    if (!url.userInfo().isEmpty()) {
        return tr("Leave the user name and password out of the server address.");
    }
    if (!secure && !isLoopbackName(url.host())) {
        return tr("The server address must start with https://. Over http:// your password would "
                  "be sent unencrypted.");
    }
    return {};
}

QFuture<QString> SyncService::connectFreshRss(const QString& serverUrl, const QString& username,
                                              const QString& password) {
    if (const QString problem = serverUrlProblem(serverUrl); !problem.isEmpty()) {
        return readyFuture(problem);
    }
    const int generation = generation_;
    return FreshRssSyncBackend::login(fetcher_, serverUrl.trimmed(), username.trimmed(), password,
                                      allowsLocalhost())
        .then(this, [this, alive = alive_, generation, serverUrl, username,
                     password](const QPair<QString, QString>& res) -> QString {
            if (!*alive || generation != generation_) return QStringLiteral("Canceled");
            if (!res.second.isEmpty()) return res.second;
            if (keychain_ == nullptr) return QStringLiteral("Keychain is unavailable.");
            QString keyErr;
            if (!keychain_->setSecret(QLatin1String(kTokenKey), res.first, &keyErr)
                || !keychain_->setSecret(QLatin1String(kPasswordKey), password, &keyErr)) {
                return keyErr.isEmpty() ? QStringLiteral("Failed to store the login in Keychain.")
                                        : keyErr;
            }
            // A run still under way belongs to the previous login.
            ++generation_;
            failures_ = 0;
            settings_.set(QStringLiteral("sync.server_url"), serverUrl.trimmed());
            settings_.set(QStringLiteral("sync.username"), username.trimmed());
            settings_.set(QStringLiteral("sync.backend"), QStringLiteral("freshrss"));
            scheduleTimer();
            return {};
        });
}

QFuture<bool> SyncService::disconnectAndClean() {
    ++generation_;
    failures_ = 0;
    if (keychain_ != nullptr) {
        QString ignored;
        keychain_->deleteSecret(QLatin1String(kTokenKey), &ignored);
        keychain_->deleteSecret(QLatin1String(kPasswordKey), &ignored);
    }
    settings_.set(QStringLiteral("sync.backend"), QStringLiteral("none"));
    settings_.set(QStringLiteral("sync.server_url"), QStringLiteral(""));
    settings_.set(QStringLiteral("sync.username"), QStringLiteral(""));

    return engine_.submit(storage::StoragePriority::Background,
                          [](storage::StorageContext& ctx) {
                              storage::SyncRepository repo(ctx.db);
                              return !repo.useAccount(QString()).has_value();
                          });
}

QString SyncService::accountName(const QString& backendId) const {
    return backendId + QLatin1Char(':')
           + settings_.value(QStringLiteral("sync.server_url")).toString().trimmed()
           + QLatin1Char(':')
           + settings_.value(QStringLiteral("sync.username")).toString().trimmed();
}

QFuture<SyncStatus> SyncService::status() {
    SyncStatus status;
    status.connected = settings_.value(QStringLiteral("sync.backend")).toString()
                       == QLatin1String("freshrss");
    status.server = settings_.value(QStringLiteral("sync.server_url")).toString();
    status.username = settings_.value(QStringLiteral("sync.username")).toString();
    // While a run is under way the queue belongs to it.
    const bool collect = status.connected && !syncing_;
    const QString account = accountName(QStringLiteral("freshrss"));
    const qint64 now = now_();
    return engine_.submit(
        storage::StoragePriority::Background,
        [status, collect, account, now](storage::StorageContext& ctx) mutable {
            storage::SyncRepository repo(ctx.db);
            QString current;
            repo.value(QStringLiteral("account"), &current);
            // Changes are found by comparison, so look before counting them.
            if (collect && current == account) {
                repo.collectFeedChanges(now);
                QString cursor;
                do {
                    QString next;
                    if (repo.collectArticleChanges(cursor, 500, now, &next)) break;
                    cursor = next;
                } while (!cursor.isEmpty());
            }
            QString lastSuccess;
            repo.value(QStringLiteral("last_success"), &lastSuccess);
            status.lastSuccess = lastSuccess.toLongLong();
            repo.value(QStringLiteral("last_error"), &status.lastError);
            repo.pendingCount(&status.pending);
            return status;
        });
}

QFuture<QString> SyncService::renewToken() {
    const QString url = settings_.value(QStringLiteral("sync.server_url")).toString().trimmed();
    const QString user = settings_.value(QStringLiteral("sync.username")).toString().trimmed();
    std::optional<QString> password;
    if (keychain_ != nullptr) {
        QString ignored;
        password = keychain_->getSecret(QLatin1String(kPasswordKey), &ignored);
    }
    const QString reconnect =
        QStringLiteral("Unauthorized. Connect again with your API password.");
    if (!password || password->isEmpty()) return readyFuture(reconnect);

    const int generation = generation_;
    return FreshRssSyncBackend::login(fetcher_, url, user, *password, allowsLocalhost())
        .then(this, [this, alive = alive_, generation,
                     reconnect](const QPair<QString, QString>& res) -> QString {
            if (!*alive || generation != generation_) return QStringLiteral("Canceled");
            if (!res.second.isEmpty()) {
                return reconnect + QLatin1Char(' ') + res.second;
            }
            QString keyErr;
            if (!keychain_->setSecret(QLatin1String(kTokenKey), res.first, &keyErr)) return keyErr;
            return {};
        });
}

QFuture<SyncRunResult> SyncService::syncNow() {
    auto backend = currentBackend();
    if (!backend || !backend->isActive()) {
        SyncRunResult r;
        r.ok = true;
        return readyFuture(r);
    }
    if (syncing_) {
        SyncRunResult r;
        r.error = QStringLiteral("Sync already in progress.");
        return readyFuture(r);
    }
    syncing_ = true;

    auto promise = std::make_shared<QPromise<SyncRunResult>>();
    promise->start();
    QFuture<SyncRunResult> out = promise->future();

    auto finish = [this, alive = alive_, promise, generation = generation_](SyncRunResult res) {
        if (*alive) {
            const bool current = generation == generation_;
            if (current && !res.ok && !res.error.isEmpty()) {
                const QString errText = res.error;
                engine_.submit(storage::StoragePriority::Background,
                               [errText](storage::StorageContext& ctx) {
                                   storage::SyncRepository(ctx.db).setValue(
                                       QStringLiteral("last_error"), errText);
                                   return true;
                               });
            }
            syncing_ = false;
            if (current) {
                failures_ = res.ok ? 0 : failures_ + 1;
                scheduleTimer();
            }
            emit syncFinished(res);
        }
        promise->addResult(std::move(res));
        promise->finish();
    };

    // An address saved by an earlier version may be one Tide no longer sends credentials to.
    if (!backendOverride_) {
        const QString problem =
            serverUrlProblem(settings_.value(QStringLiteral("sync.server_url")).toString());
        if (!problem.isEmpty()) {
            SyncRunResult r;
            r.error = problem;
            finish(r);
            return out;
        }
    }

    runCycle(backend).then(this, [this, finish](const SyncRunResult& first) {
        if (first.ok || backendOverride_ || !isUnauthorized(first.error)) {
            finish(first);
            return;
        }
        // The token expired or was revoked: sign in once more, then run once more.
        renewToken().then(this, [this, finish, first](const QString& error) {
            if (!error.isEmpty()) {
                SyncRunResult res = first;
                res.error = error;
                finish(res);
                return;
            }
            runCycle(currentBackend()).then(this, finish);
        });
    });
    return out;
}

QFuture<SyncRunResult> SyncService::runCycle(std::shared_ptr<ISyncBackend> backend) {
    const qint64 now = now_();
    const QString account = accountName(backend->id());
    const int generation = generation_;

    auto promise = std::make_shared<QPromise<SyncRunResult>>();
    promise->start();
    QFuture<SyncRunResult> out = promise->future();

    auto complete = [promise](SyncRunResult res) {
        promise->addResult(std::move(res));
        promise->finish();
    };

    // Step 3: Pull remote subscriptions & state, then merge locally.
    auto pullAndMerge = [this, alive = alive_, backend, now, generation,
                         complete](int pushedCount) {
        if (!*alive) {
            complete(SyncRunResult{false, pushedCount, 0, false, QStringLiteral("Canceled")});
            return;
        }
        backend->pullSnapshot().then(this, [this, alive, now, generation, pushedCount,
                                            complete](const RemoteSyncSnapshot& snap) {
                if (!*alive || generation != generation_) {
                    complete(
                        SyncRunResult{false, pushedCount, 0, false, QStringLiteral("Canceled")});
                    return;
                }
                if (!snap.ok) {
                    complete(SyncRunResult{false, pushedCount, 0, false, snap.error});
                    return;
                }
                engine_
                    .submit(storage::StoragePriority::Background,
                            [snap, now, pushedCount](storage::StorageContext& ctx) {
                                SyncRunResult res;
                                res.pushedChanges = pushedCount;
                                storage::SyncRepository repo(ctx.db);
                                bool feedsChanged = false;
                                if (auto err = repo.mergeSubscriptions(snap.subscriptions, now,
                                                                       &feedsChanged)) {
                                    res.error = err->message;
                                    return res;
                                }
                                res.subscriptionsChanged = feedsChanged;
                                // Open lists and counts follow what is announced here.
                                if (feedsChanged) ctx.deltas.feedsChanged();
                                repo.linkItems(snap.items, now);
                                QString waitCursor;
                                do {
                                    QString next;
                                    if (repo.retryWaiting(waitCursor, 200, now, &next)) break;
                                    waitCursor = next;
                                } while (!waitCursor.isEmpty());

                                QString stateCursor;
                                int changedTotal = 0;
                                do {
                                    QString next;
                                    QVector<qint64> changed;
                                    if (repo.applyRemoteState(snap.state, stateCursor, 500, now,
                                                              &changed, &next)) {
                                        break;
                                    }
                                    ctx.deltas.updated(changed);
                                    changedTotal += static_cast<int>(changed.size());
                                    stateCursor = next;
                                } while (!stateCursor.isEmpty());

                                repo.setValue(QStringLiteral("last_success"), QString::number(now));
                                repo.removeValue(QStringLiteral("last_error"));
                                res.remoteArticlesChanged = changedTotal;
                                res.ok = true;
                                return res;
                            })
                    .then(this, [complete](const SyncRunResult& res) { complete(res); });
            });
    };

    // Step 2: Drain ALL pending sync_dirty batches sequentially BEFORE pulling.
    constexpr int kMaxPushBatches = 200;
    auto pushNext = std::make_shared<std::function<void(int, int)>>();
    *pushNext = [this, alive = alive_, backend, complete, pullAndMerge,
                 pushNext](int pushedSoFar, int batchesRun) {
        if (!*alive || batchesRun >= kMaxPushBatches) {
            // Resetting *pushNext destroys this lambda and its captures, so copy them first.
            const auto done = complete;
            const auto pull = pullAndMerge;
            const bool gone = !*alive;
            const int pushed = pushedSoFar;
            *pushNext = nullptr;
            if (gone) {
                done(SyncRunResult{false, pushed, 0, false, QStringLiteral("Canceled")});
            } else {
                pull(pushed);
            }
            return;
        }
        engine_
            .submit(storage::StoragePriority::Background,
                    [](storage::StorageContext& ctx) {
                        QVector<storage::SyncChange> batch;
                        storage::SyncRepository(ctx.db).nextBatch(50, &batch);
                        return batch;
                    })
            .then(this, [this, alive, backend, complete, pullAndMerge, pushNext, pushedSoFar,
                         batchesRun](const QVector<storage::SyncChange>& batch) {
                if (!*alive) {
                    *pushNext = nullptr;
                    complete(
                        SyncRunResult{false, pushedSoFar, 0, false, QStringLiteral("Canceled")});
                    return;
                }
                if (batch.isEmpty()) {
                    *pushNext = nullptr;
                    pullAndMerge(pushedSoFar);
                    return;
                }
                backend->pushBatch(batch).then(
                    this, [this, alive, batch, complete, pushNext, pushedSoFar,
                           batchesRun](const QString& pushErr) {
                        if (!*alive) {
                            *pushNext = nullptr;
                            complete(SyncRunResult{false, pushedSoFar, 0, false,
                                                   QStringLiteral("Canceled")});
                            return;
                        }
                        if (!pushErr.isEmpty()) {
                            *pushNext = nullptr;
                            complete(SyncRunResult{false, pushedSoFar, 0, false, pushErr});
                            return;
                        }
                        const int nextTotal = pushedSoFar + static_cast<int>(batch.size());
                        engine_
                            .submit(storage::StoragePriority::Background,
                                    [batch](storage::StorageContext& ctx) {
                                        storage::SyncRepository repo(ctx.db);
                                        repo.markPushed(batch);
                                        return true;
                                    })
                            .then(this, [pushNext, nextTotal, batchesRun](bool) {
                                if (*pushNext) (*pushNext)(nextTotal, batchesRun + 1);
                            });
                    });
            });
    };

    // Step 1: Collect local article & feed changes into sync_dirty, then drain push batches.
    engine_
        .submit(storage::StoragePriority::Background,
                [account, now](storage::StorageContext& ctx) {
                    storage::SyncRepository repo(ctx.db);
                    repo.useAccount(account);
                    repo.collectFeedChanges(now);
                    QString cursor;
                    do {
                        QString next;
                        if (repo.collectArticleChanges(cursor, 500, now, &next)) break;
                        cursor = next;
                    } while (!cursor.isEmpty());
                    return true;
                })
        .then(this, [alive = alive_, pushNext, complete](bool) {
            if (!*alive) {
                *pushNext = nullptr;
                complete(SyncRunResult{false, 0, 0, false, QStringLiteral("Canceled")});
                return;
            }
            (*pushNext)(0, 0);
        });

    return out;
}

}  // namespace tide::services
