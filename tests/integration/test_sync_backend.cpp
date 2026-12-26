// FreshRSS sync against a stateful imitation of the Google Reader API on 127.0.0.1: what is pushed
// and pulled, which side wins, signing in again, backoff, and where credentials may go.
#include <catch2/catch_test_macros.hpp>

#include <QTest>
#include <QSignalSpy>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QPromise>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrlQuery>

#include <memory>

#include "storage/storage_signals.h"
#include "net/http_fetcher.h"
#include "platform/interfaces/keychain_bridge.h"
#include "services/sync_service.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "support/local_http_fixture.h"
#include "support/sanitizer.h"
#include "support/storage_fixture.h"
#include "integration/area_helpers.h"

namespace tide {
namespace {

constexpr qint64 kNow = 1'798'000'000;

class MemoryKeychain final : public platform::IKeychainBridge {
public:
    bool setSecret(const QString& key, const QString& secret, QString*) override {
        secrets.insert(key, secret);
        return true;
    }
    std::optional<QString> getSecret(const QString& key, QString*) const override {
        if (!secrets.contains(key)) return std::nullopt;
        return secrets.value(key);
    }
    bool deleteSecret(const QString& key, QString*) override {
        secrets.remove(key);
        return true;
    }
    QHash<QString, QString> secrets;
};

// Lists of ids carry decimal numbers and item contents the long form, as FreshRSS does.
class GReader : public QTcpServer {
public:
    struct Item {
        QString feedUrl;
        QString url;
        bool read = false;
        bool starred = false;
    };

    QMap<QString, QString> subscriptions;  // Feed URL to label.
    QMap<qint64, Item> items;
    QString password = QStringLiteral("pw");
    QString nextToken = QStringLiteral("token-1");
    QSet<QString> validTokens;
    int failWith = 0;              // Status for every call after sign-in.
    QByteArray unreadAnswer;       // Replaces the unread list.
    QStringList requests;          // "METHOD path"
    QVector<QUrlQuery> editTags;
    int logins = 0;

    GReader() {
        REQUIRE(listen(QHostAddress::LocalHost, 0));
        connect(this, &QTcpServer::newConnection, this, [this] {
            QTcpSocket* socket = nextPendingConnection();
            auto buffer = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, this,
                    [this, socket, buffer] { read(socket, buffer.get()); });
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        });
    }

    QString url() const { return QStringLiteral("http://127.0.0.1:%1").arg(serverPort()); }

private:
    void read(QTcpSocket* socket, QByteArray* buffer) {
        buffer->append(socket->readAll());
        const qsizetype end = buffer->indexOf("\r\n\r\n");
        if (end < 0) return;
        const QList<QByteArray> lines = buffer->left(end).split('\n');
        QByteArray token;
        qsizetype length = 0;
        for (const QByteArray& line : lines) {
            const QByteArray lower = line.toLower();
            if (lower.startsWith("content-length:")) length = line.mid(15).trimmed().toLongLong();
            const qsizetype auth = line.indexOf("GoogleLogin auth=");
            if (auth >= 0) token = line.mid(auth + 17).trimmed();
        }
        if (buffer->size() < end + 4 + length) return;
        const QByteArray body = buffer->mid(end + 4, length);
        const QList<QByteArray> first = lines.first().trimmed().split(' ');
        buffer->clear();

        int status = 200;
        const QByteArray reply = answer(first.value(0), first.value(1), token, body, &status);
        socket->write("HTTP/1.1 " + QByteArray::number(status) + " Scripted\r\nContent-Length: "
                      + QByteArray::number(reply.size()) + "\r\nConnection: close\r\n\r\n" + reply);
        socket->disconnectFromHost();
    }

    static QUrlQuery form(const QByteArray& body) { return QUrlQuery(QString::fromUtf8(body)); }
    static QString value(const QUrlQuery& query, const QString& key) {
        return query.queryItemValue(key, QUrl::FullyDecoded);
    }
    static QByteArray json(const QJsonObject& object) {
        return QJsonDocument(object).toJson(QJsonDocument::Compact);
    }

    QByteArray answer(const QByteArray& method, const QByteArray& path, const QByteArray& token,
                      const QByteArray& body, int* status) {
        requests.append(QString::fromLatin1(method + ' ' + path));
        if (path == "/accounts/ClientLogin") {
            ++logins;
            if (value(form(body), QStringLiteral("Passwd")) != password) {
                *status = 401;
                return "Error=BadAuthentication";
            }
            validTokens.insert(nextToken);
            return "Auth=" + nextToken.toUtf8() + "\n";
        }
        if (!validTokens.contains(QString::fromUtf8(token))) {
            *status = 401;
            return "Unauthorized";
        }
        if (failWith != 0) {
            *status = failWith;
            return "broken";
        }
        if (path.contains("/subscription/list")) {
            QJsonArray list;
            for (auto it = subscriptions.cbegin(); it != subscriptions.cend(); ++it) {
                QJsonObject feed{{"id", "feed/" + it.key()}, {"url", it.key()},
                                 {"title", it.key()}};
                if (!it.value().isEmpty()) {
                    feed.insert("categories", QJsonArray{QJsonObject{{"label", it.value()}}});
                }
                list.append(feed);
            }
            return json({{"subscriptions", list}});
        }
        if (path.contains("/stream/items/ids")) {
            const bool unread = path.contains("xt=");
            if (unread && !unreadAnswer.isEmpty()) return unreadAnswer;
            QJsonArray refs;
            for (auto it = items.cbegin(); it != items.cend(); ++it) {
                if (unread ? !it->read : it->starred) {
                    refs.append(QJsonObject{{"id", QString::number(it.key())}});
                }
            }
            return json({{"itemRefs", refs}});
        }
        if (path.contains("/stream/contents")) {
            QJsonArray list;
            for (auto it = items.cbegin(); it != items.cend(); ++it) {
                list.append(QJsonObject{
                    {"id", QStringLiteral("tag:google.com,2005:reader/item/%1")
                               .arg(it.key(), 16, 16, QLatin1Char('0'))},
                    {"title", it->url},
                    {"origin", QJsonObject{{"streamId", "feed/" + it->feedUrl}}},
                    {"canonical", QJsonArray{QJsonObject{{"href", it->url}}}}});
            }
            return json({{"items", list}});
        }
        if (path.contains("/edit-tag")) {
            const QUrlQuery query = form(body);
            editTags.append(query);
            const bool add = query.hasQueryItem(QStringLiteral("a"));
            const QString tag = value(query, add ? QStringLiteral("a") : QStringLiteral("r"));
            for (const QString& id :
                 query.allQueryItemValues(QStringLiteral("i"), QUrl::FullyDecoded)) {
                const qint64 number = id.section(QLatin1Char('/'), -1).toLongLong(nullptr, 16);
                if (!items.contains(number)) continue;
                if (tag.endsWith(QLatin1String("/read"))) items[number].read = add;
                if (tag.endsWith(QLatin1String("/starred"))) items[number].starred = add;
            }
            return "OK";
        }
        if (path.contains("/subscription/edit")) {
            const QUrlQuery query = form(body);
            const QString feed = value(query, QStringLiteral("s")).mid(5);
            if (value(query, QStringLiteral("ac")) == QLatin1String("unsubscribe")) {
                subscriptions.remove(feed);
            } else {
                subscriptions.insert(
                    feed, value(query, QStringLiteral("a")).section(QLatin1Char('/'), -1));
            }
            return "OK";
        }
        *status = 404;
        return "no such path";
    }
};

template <typename T>
T await(QFuture<T> future) {
    REQUIRE(test::waitFor([&] { return future.isFinished(); }, 40'000 * test::kTimeScale));
    return future.result();
}

net::FetcherOptions loopback() {
    net::FetcherOptions options;
    options.allowLoopbackForTests = true;
    return options;
}

struct Sync {
    test::StorageFixture sf;
    GReader server;
    net::HttpFetcher fetcher{loopback()};
    MemoryKeychain keychain;
    services::SyncService sync{sf.engine(), fetcher, sf.settings(), &keychain};
    qint64 feed = 0;
    QVector<qint64> articles;

    Sync() {
        sync.setClock([] { return kNow; });
        sync.setAllowLocalhostForTests(true);
    }

    // One feed both sides have, with `count` unread articles. Item n of the server is article n.
    void share(int count) {
        const Feed shared = test::feedNamed(QStringLiteral("shared"));
        feed = sf.addFeed(shared);
        server.subscriptions.insert(shared.url, {});
        for (int i = 0; i < count; ++i) {
            const storage::IngestArticle article =
                test::article(QStringLiteral("g%1").arg(i), QStringLiteral("Title %1").arg(i));
            articles.append(test::addArticle(sf, feed, article));
            server.items.insert(1'700'000'000'000 + i, {shared.url, article.url});
        }
    }
    GReader::Item item(int n) const { return server.items.value(1'700'000'000'000 + n); }

    void connectAndSync() {
        REQUIRE(await(sync.connectFreshRss(server.url(), QStringLiteral("alice"),
                                           QStringLiteral("pw")))
                    .isEmpty());
        run();
    }
    void run() {
        const services::SyncRunResult result = await(sync.syncNow());
        INFO(result.error.toStdString());
        REQUIRE(result.ok);
    }
    void setRead(int n) {
        sf.run([&](storage::StorageContext& ctx) {
            test::StorageFixture::check(
                storage::ArticleRepository(ctx.db).setRead(articles[n], true, kNow - 500));
            return true;
        });
    }
    void setStarred(int n) {
        sf.run([&](storage::StorageContext& ctx) {
            test::StorageFixture::check(
                storage::ArticleRepository(ctx.db).setStarred(articles[n], true));
            return true;
        });
    }
    QString column(const QString& name, int n) {
        return test::scalar(sf, QStringLiteral("SELECT %1 FROM article WHERE id = %2")
                                    .arg(name)
                                    .arg(articles[n]));
    }
};

// A backend that fails until told otherwise, for the schedule.
class FlakyBackend final : public services::ISyncBackend {
public:
    bool fail = true;
    QString id() const override { return QStringLiteral("flaky"); }
    bool isActive() const override { return true; }
    QFuture<QString> pushBatch(const QVector<storage::SyncChange>&) override {
        return ready(QString());
    }
    QFuture<services::RemoteSyncSnapshot> pullSnapshot() override {
        services::RemoteSyncSnapshot snapshot;
        snapshot.ok = !fail;
        if (fail) snapshot.error = QStringLiteral("down");
        return ready(snapshot);
    }

private:
    template <typename T>
    static QFuture<T> ready(T value) {
        QPromise<T> promise;
        promise.start();
        promise.addResult(std::move(value));
        promise.finish();
        return promise.future();
    }
};

}  // namespace

TEST_CASE("read and star changes are pushed and leave the queue", "[sync_backend]") {
    Sync f;
    f.share(5);
    f.connectAndSync();
    // Both sides agree that everything is unread, although they spell the item ids differently.
    CHECK(test::scalar(f.sf, QStringLiteral("SELECT count(*) FROM article WHERE is_read")) == "0");

    for (int n : {0, 1, 2}) f.setRead(n);
    f.setStarred(3);
    CHECK(await(f.sync.status()).pending == 4);
    f.run();

    REQUIRE(f.server.editTags.size() == 2);
    for (int n : {0, 1, 2}) CHECK(f.item(n).read);
    CHECK(f.item(3).starred);
    CHECK_FALSE(f.item(3).read);
    CHECK_FALSE(f.item(4).read);
    const auto status = await(f.sync.status());
    CHECK(status.pending == 0);
    CHECK(status.lastSuccess == kNow);
    CHECK(status.lastError.isEmpty());
}

TEST_CASE("a pulled read and star are applied, and a local read beats a remote unread",
          "[sync_backend]") {
    Sync f;
    f.share(3);
    f.setRead(2);  // Read before the two were ever compared.
    f.connectAndSync();
    CHECK(f.column(QStringLiteral("is_read"), 2) == "1");

    f.server.items[1'700'000'000'000].read = true;
    f.server.items[1'700'000'000'001].starred = true;
    f.run();
    CHECK(f.column(QStringLiteral("is_read"), 0) == "1");
    CHECK(f.column(QStringLiteral("read_at"), 0) == QString::number(kNow));
    CHECK(f.column(QStringLiteral("is_starred"), 1) == "1");
    CHECK(f.column(QStringLiteral("is_read"), 1) == "0");
    // The local read was sent to the server, and keeps its own time.
    CHECK(f.item(2).read);
    CHECK(f.column(QStringLiteral("read_at"), 2) == QString::number(kNow - 500));
}

TEST_CASE("what a sync changes is announced to the screens", "[sync_backend]") {
    Sync f;
    f.share(2);
    f.connectAndSync();
    QSignalSpy changed(f.sf.engine().storageSignals(), &storage::StorageSignals::articlesChanged);
    QSignalSpy feeds(f.sf.engine().storageSignals(), &storage::StorageSignals::feedsChanged);

    f.server.items[1'700'000'000'000].read = true;
    f.server.subscriptions.insert(QStringLiteral("https://new.example/feed.xml"), {});
    f.run();
    REQUIRE(QTest::qWaitFor([&] { return changed.count() > 0 && feeds.count() > 0; },
                            5'000 * test::kTimeScale));
    CHECK(changed.first().first().value<QVector<qint64>>().contains(f.articles[0]));
}

TEST_CASE("of two read states the read one wins, then the newer", "[sync_backend]") {
    using storage::newestReadWins;
    CHECK(newestReadWins({true, 100}, {true, 200}).readAt == 200);
    CHECK(newestReadWins({true, 300}, {true, 200}).readAt == 300);
    CHECK(newestReadWins({true, 100}, {false, 0}).read);
    CHECK(newestReadWins({false, 0}, {true, 200}).readAt == 200);
    CHECK_FALSE(newestReadWins({false, 0}, {false, 0}).read);
}

TEST_CASE("a pushed unsubscribe is not undone by the next pull", "[sync_backend]") {
    Sync f;
    f.share(1);
    const Feed other = test::feedNamed(QStringLiteral("other"));
    f.server.subscriptions.insert(other.url, QStringLiteral("News"));
    f.connectAndSync();
    REQUIRE(test::column(f.sf, QStringLiteral("SELECT url FROM feed")).size() == 2);

    test::execute(f.sf, QStringLiteral("DELETE FROM feed WHERE url = '%1'").arg(other.url));
    f.run();
    CHECK_FALSE(f.server.subscriptions.contains(other.url));
    f.run();
    CHECK(test::column(f.sf, QStringLiteral("SELECT url FROM feed")).size() == 1);
}

TEST_CASE("a failed push keeps the change for the next run", "[sync_backend]") {
    Sync f;
    f.share(1);
    f.connectAndSync();
    f.setRead(0);
    f.server.failWith = 500;
    CHECK_FALSE(await(f.sync.syncNow()).ok);
    const auto failed = await(f.sync.status());
    CHECK(failed.pending == 1);
    CHECK(failed.lastError.contains(QStringLiteral("500")));
    CHECK_FALSE(f.item(0).read);

    f.server.failWith = 0;
    f.run();
    CHECK(f.item(0).read);
    CHECK(await(f.sync.status()).pending == 0);
}

TEST_CASE("an expired token is renewed once", "[sync_backend]") {
    Sync f;
    f.share(1);
    f.connectAndSync();
    REQUIRE(f.server.logins == 1);
    CHECK(f.keychain.secrets.value(QStringLiteral("sync.password")) == "pw");

    f.server.validTokens.clear();
    f.server.nextToken = QStringLiteral("token-2");
    f.run();
    CHECK(f.server.logins == 2);
    CHECK(f.keychain.secrets.value(QStringLiteral("sync.token")) == "token-2");

    // The password changed on the server: one more attempt, then it says so.
    f.server.validTokens.clear();
    f.server.password = QStringLiteral("changed");
    const auto refused = await(f.sync.syncNow());
    CHECK_FALSE(refused.ok);
    CHECK(refused.error.startsWith(QStringLiteral("Unauthorized")));
    CHECK(f.server.logins == 3);
    CHECK(await(f.sync.status()).lastError.startsWith(QStringLiteral("Unauthorized")));

    // The password is in the Keychain and nowhere else.
    for (const char* name : {"tide.db", "tide.db-wal"}) {
        QFile db(f.sf.filePath(QLatin1String(name)));
        if (db.open(QIODevice::ReadOnly)) CHECK_FALSE(db.readAll().contains("sync.password"));
    }
    REQUIRE(await(f.sync.disconnectAndClean()));
    CHECK(f.keychain.secrets.isEmpty());
}

TEST_CASE("an answer that is not from a reader server changes nothing", "[sync_backend]") {
    Sync f;
    f.share(2);
    f.connectAndSync();
    for (const QByteArray& page : {QByteArray("<html>Sign in to the Wi-Fi</html>"),
                                   QByteArray(R"({"error":"no"})")}) {
        f.server.unreadAnswer = page;
        CHECK_FALSE(await(f.sync.syncNow()).ok);
    }
    CHECK(test::scalar(f.sf, QStringLiteral("SELECT count(*) FROM article WHERE is_read")) == "0");
}

TEST_CASE("with sync off nothing is sent", "[sync_backend]") {
    Sync f;
    f.share(1);
    f.sync.start();
    CHECK(f.sync.scheduledDelayMs() == 0);
    CHECK(await(f.sync.syncNow()).ok);
    CHECK_FALSE(await(f.sync.status()).connected);
    CHECK(f.server.requests.isEmpty());
}

TEST_CASE("failures double the wait and a success restores it", "[sync_backend]") {
    Sync f;
    auto backend = std::make_shared<FlakyBackend>();
    f.sync.setBackendOverride(backend);
    f.sync.start();
    constexpr int kMinute = 60'000;
    CHECK(f.sync.scheduledDelayMs() == 15 * kMinute);
    for (const int expected : {30, 60, 120, 240, 360, 360}) {
        CHECK_FALSE(await(f.sync.syncNow()).ok);
        CHECK(f.sync.scheduledDelayMs() == expected * kMinute);
    }
    backend->fail = false;
    CHECK(await(f.sync.syncNow()).ok);
    CHECK(f.sync.scheduledDelayMs() == 15 * kMinute);
}

TEST_CASE("sync sends no password over plain http", "[sync_backend]") {
    using services::SyncService;
    for (const char* ok : {"https://rss.example.com/api/greader.php", "http://localhost:8080",
                           "http://127.0.0.1/x", "http://[::1]:8080"}) {
        CHECK(SyncService::serverUrlProblem(QLatin1String(ok)).isEmpty());
    }
    for (const char* bad :
         {"http://rss.example.com", "http://192.168.1.10/api", "http://127.0.0.1.example.com",
          "http://localhost.example.com", "ftp://rss.example.com", "rss.example.com",
          "https://alice:pw@rss.example.com", ""}) {
        CHECK_FALSE(SyncService::serverUrlProblem(QLatin1String(bad)).isEmpty());
    }

    Sync f;
    // A private address and a reserved name: neither could leave this machine if the check failed.
    const QString refused = await(f.sync.connectFreshRss(
        QStringLiteral("http://10.255.255.1"), QStringLiteral("alice"), QStringLiteral("pw")));
    CHECK(refused.contains(QStringLiteral("https://")));
    CHECK(f.keychain.secrets.isEmpty());
    CHECK(f.sf.settings().value(QStringLiteral("sync.backend")).toString() == "none");

    // An address saved before the rule existed is not used either.
    f.sf.settings().set(QStringLiteral("sync.server_url"),
                        QStringLiteral("http://freshrss.invalid"));
    f.sf.settings().set(QStringLiteral("sync.backend"), QStringLiteral("freshrss"));
    f.keychain.secrets.insert(QStringLiteral("sync.token"), QStringLiteral("old"));
    const auto result = await(f.sync.syncNow());
    CHECK_FALSE(result.ok);
    CHECK(result.error.contains(QStringLiteral("https://")));
}

}  // namespace tide
