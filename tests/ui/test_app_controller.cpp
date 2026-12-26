// The composition root: what it wires between the system, the window and the services.
#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QDateTime>
#include <QFile>
#include <QFileOpenEvent>
#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

#include "app/app_controller.h"
#include "platform/interfaces/keychain_bridge.h"
#include "platform/interfaces/notification_bridge.h"
#include "services/fetch_scheduler.h"
#include "services/ingest_pipeline.h"
#include "services/settings_store.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/storage_engine.h"
#include "support/sanitizer.h"
#include "ui/dialogs/add_feed_dialog.h"
#include "ui/dialogs/import_report_dialog.h"
#include "ui/shell/main_window.h"

namespace tide {
namespace {

// Nothing listens here, and the URL guard refuses loopback before a connection is made.
const QString kFeedUrl = QStringLiteral("http://127.0.0.1:9/feed");

class Keychain final : public platform::IKeychainBridge {
public:
    bool setSecret(const QString& key, const QString& secret, QString*) override {
        secrets_.insert(key, secret);
        return true;
    }
    std::optional<QString> getSecret(const QString& key, QString*) const override {
        if (!secrets_.contains(key)) return std::nullopt;
        return secrets_.value(key);
    }
    bool deleteSecret(const QString& key, QString*) override {
        secrets_.remove(key);
        return true;
    }

private:
    QHash<QString, QString> secrets_;
};

// The controller owns it; the test keeps a pointer to the count.
class Notifications final : public platform::INotificationBridge {
public:
    explicit Notifications(int* requests) : requests_(requests) {}
    void requestAuthorization() override { ++*requests_; }
    void deliver(const platform::PlatformNotification&) override {}
    void removeDeliveredForFeed(qint64) override {}

private:
    int* requests_;
};

struct App {
    App() {
        QStandardPaths::setTestModeEnabled(true);
        controller.useBridges(std::make_unique<Keychain>(),
                              std::make_unique<Notifications>(&authorizationRequests));
        QString error;
        const bool started = controller.start(&error);
        INFO(error.toStdString());
        REQUIRE(started);
    }

    template <typename Fn>
    auto run(Fn&& fn) {
        auto future = controller.storageEngine()->submit(storage::StoragePriority::Interactive,
                                                         std::forward<Fn>(fn));
        future.waitForFinished();
        return future.result();
    }

    QTemporaryDir dir;
    int authorizationRequests = 0;
    app::AppController controller{dir.path()};
};

bool showsText(const QWidget& widget, const QString& text) {
    for (const QLineEdit* edit : widget.findChildren<QLineEdit*>()) {
        if (edit->text() == text) return true;
    }
    return false;
}

}  // namespace

TEST_CASE("The app asks to notify at start and follows the network", "[app_controller]") {
    App app;
    CHECK(app.authorizationRequests == 1);

    const auto* banner = app.controller.mainWindow()->findChild<QLabel*>(
        QStringLiteral("mainWindow.offlineBanner"));
    REQUIRE(banner != nullptr);
    app.controller.applyReachability(QNetworkInformation::Reachability::Disconnected);
    CHECK_FALSE(banner->isHidden());
    CHECK(app.controller.fetchScheduler()->stats().paused);
    app.controller.applyReachability(QNetworkInformation::Reachability::Online);
    CHECK(banner->isHidden());
    app.controller.applyReachability(QNetworkInformation::Reachability::Unknown);
    CHECK(banner->isHidden());
}

TEST_CASE("Links and files opened from Finder arrive like launch arguments", "[app_controller]") {
    app::OpenRequestFilter filter;
    qApp->installEventFilter(&filter);
    const QString url = QStringLiteral("https://example.com/feed.xml?a=1&b=2");
    QFileOpenEvent link{QUrl(QStringLiteral("tide://subscribe?url=") +
                             QString::fromLatin1(QUrl::toPercentEncoding(url)))};
    // Before the app is ready, as when the link is what launched it.
    QApplication::sendEvent(qApp, &link);

    App app;
    QStringList arguments;
    filter.setHandler([&](const QString& argument) {
        arguments.append(argument);
        app.controller.handleLaunchArgument(argument);
    });
    REQUIRE(arguments.size() == 1);
    auto* window = app.controller.mainWindow();
    const auto dialogs = window->findChildren<ui::AddFeedDialog*>();
    REQUIRE(dialogs.size() == 1);
    CHECK(showsText(*dialogs.first(), url));

    const QString path = app.dir.filePath(QStringLiteral("feeds.opml"));
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly));
    file.write("<opml version=\"2.0\"><body><outline type=\"rss\" text=\"A\" xmlUrl=\"" +
               kFeedUrl.toUtf8() + "\"/></body></opml>");
    file.close();
    QFileOpenEvent opened(path);
    QApplication::sendEvent(qApp, &opened);
    REQUIRE(arguments.size() == 2);
    CHECK(arguments.last() == path);
    REQUIRE(QTest::qWaitFor(
        [&] { return window->findChild<ui::ImportReportDialog*>() != nullptr; }, 10'000));
    CHECK(window->findChild<ui::ImportReportDialog*>()->report().importedCount == 1);
    qApp->removeEventFilter(&filter);
}

TEST_CASE("Retention also runs after the first ingest of a session", "[app_controller]") {
    App app;
    REQUIRE(app.controller.settingsStore()->set(QStringLiteral("retention.per_feed_default"), 1));
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const qint64 longAgo = now - 90 * 86400;

    const Feed feed = app.run([&](storage::StorageContext& context) {
        Feed row;
        row.url = kFeedUrl;
        row.urlKey = kFeedUrl;
        row.title = QStringLiteral("A");
        row.nextFetchAt = now + 86400;  // The scheduler leaves it alone.
        qint64 id = 0;
        storage::FeedRepository(context.db).insert(row, &id);
        row.id = id;
        return row;
    });
    // Two posts that were read long ago: more than the limit of one, and unprotected.
    const auto addOldPosts = [&](const QStringList& guids) {
        app.run([&](storage::StorageContext& context) {
            storage::ArticleRepository articles(context.db);
            for (const QString& guid : guids) {
                storage::IngestArticle article;
                article.guid = guid;
                article.title = guid;
                article.hash = guid;
                article.publishedAt = longAgo;
                storage::UpsertOutcome outcome;
                articles.upsert(feed.id, article, longAgo, 0, &outcome);
                articles.setRead(outcome.id, true, longAgo);
            }
            return true;
        });
    };
    const auto posts = [&] {
        return app.run([&](storage::StorageContext& context) {
            int count = 0;
            storage::ArticleRepository(context.db)
                .count(Scope::feed(feed.id), storage::PageFilter{}, &count);
            return count;
        });
    };
    const auto ingest = [&](const QByteArray& guid) {
        services::IngestJob job;
        job.feed = feed;
        job.response.status = net::FetchStatus::Ok;
        job.response.httpStatus = 200;
        job.response.finalUrl = QUrl(feed.url);
        job.response.body = std::make_shared<const QByteArray>(
            "<?xml version=\"1.0\"?><rss version=\"2.0\"><channel><title>A</title>"
            "<link>http://127.0.0.1:9/</link><item><guid>" +
            guid + "</guid><title>new</title></item></channel></rss>");
        job.startedAt = now;
        job.finishedAt = now;
        const auto future = app.controller.ingestPipeline()->ingest(job);
        REQUIRE(QTest::qWaitFor([&] { return future.isFinished(); }, 10'000));
        REQUIRE(future.result().ok);
    };

    addOldPosts({QStringLiteral("old1"), QStringLiteral("old2")});
    REQUIRE(posts() == 2);
    ingest("new1");
    CHECK(QTest::qWaitFor([&] { return posts() == 1; }, 10'000));

    // Once only; after that the six-hour timer is in charge.
    addOldPosts({QStringLiteral("old3"), QStringLiteral("old4")});
    ingest("new2");
    QTest::qWait(300);
    CHECK(posts() == 4);
}

TEST_CASE("Maintenance backs the database up once a day", "[app_controller]") {
    App app;
    const QDir backups(app.dir.filePath(QStringLiteral("backups")));
    const auto snapshots = [&] {
        return backups.entryList({QStringLiteral("tide-*.db")}, QDir::Files).size();
    };
    CHECK(snapshots() == 0);

    app.controller.runMaintenanceIfDue();
    REQUIRE(QTest::qWaitFor(
        [&] { return QFile::exists(app.dir.filePath(QStringLiteral("last-maintenance"))); },
        20'000 * test::kTimeScale));
    CHECK(snapshots() == 1);

    // Already done today.
    app.controller.runMaintenanceIfDue();
    QTest::qWait(500);
    CHECK(snapshots() == 1);
}

}  // namespace tide
