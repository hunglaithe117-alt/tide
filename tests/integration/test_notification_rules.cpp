// What may raise a notification (T5.6b a, b, c): grouping, quiet hours, muted feeds and rules.
// The clock is injected and the notification centre is a recorder.
#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QTime>

#include "integration/area_helpers.h"
#include "platform/interfaces/notification_bridge.h"
#include "services/notification_service.h"
#include "services/post_ingest_sink.h"

namespace tide {
namespace {

using services::NotificationService;
using test::finished;

class Centre final : public platform::INotificationBridge {
public:
    void requestAuthorization() override {}
    void deliver(const platform::PlatformNotification& n) override { delivered.append(n); }
    void removeDeliveredForFeed(qint64) override {}

    QVector<platform::PlatformNotification> delivered;
};

struct World {
    test::StorageFixture storage;
    Centre centre;
    qint64 now = 1'798'000'000;
    QTime clock{14, 0};
    NotificationService service{storage.engine(), storage.settings(), &centre};
    int next = 0;

    World() {
        service.setClock([this] { return now; }, [this] { return clock; });
    }

    qint64 feed(bool notifies = true) {
        Feed feed = test::feedNamed(QStringLiteral("f%1").arg(++next));
        feed.notifyNew = notifies;
        return storage.addFeed(feed);
    }
    qint64 article(qint64 feedId) {
        const QString name = QStringLiteral("a%1").arg(++next);
        return test::addArticle(storage, feedId, test::article(name, name));
    }

    // Waits until the service's storage read and what it posts back have run.
    // Twice, since an update reads once more.
    void settle() {
        for (int round = 0; round < 2; ++round) {
            finished(storage.engine().submit(storage::StoragePriority::Background,
                                             [](storage::StorageContext&) { return true; }));
            for (int i = 0; i < 5; ++i) QCoreApplication::processEvents();
        }
    }
    void commit(qint64 feedId, const QVector<qint64>& inserted,
                const QVector<qint64>& byRule = {}) {
        service.articlesCommitted({feedId, false, inserted, {}, byRule});
        settle();
    }
    void quietHours() {
        REQUIRE(storage.settings().set(QStringLiteral("notifications.quiet_hours_enabled"), true));
        REQUIRE(storage.settings().set(QStringLiteral("notifications.quiet_start"),
                                       QStringLiteral("22:00")));
        REQUIRE(storage.settings().set(QStringLiteral("notifications.quiet_end"),
                                       QStringLiteral("08:00")));
    }
};

}  // namespace

TEST_CASE("three new articles from one fetch make one notification", "[notification_rules]") {
    World w;
    const qint64 feed = w.feed();
    w.commit(feed, {w.article(feed), w.article(feed), w.article(feed)});
    REQUIRE(w.centre.delivered.size() == 1);
    CHECK(w.centre.delivered.first().body == QStringLiteral("3 new articles"));
}

TEST_CASE("three articles arriving within ten minutes are one notification",
          "[notification_rules]") {
    World w;
    const qint64 feed = w.feed();
    for (int i = 0; i < 3; ++i) {
        w.commit(feed, {w.article(feed)});
        w.now += 4 * 60;
    }
    // Delivered three times under one identifier, so the system shows one; only the first alerts.
    REQUIRE(w.centre.delivered.size() == 3);
    for (const auto& delivered : w.centre.delivered) {
        CHECK(delivered.identifier == w.centre.delivered.first().identifier);
    }
    CHECK_FALSE(w.centre.delivered[0].quiet);
    CHECK(w.centre.delivered[1].quiet);
    CHECK(w.centre.delivered[2].quiet);
    CHECK(w.centre.delivered.last().body == QStringLiteral("3 new articles"));

    w.now += NotificationService::kPerFeedCooldownSecs;
    w.commit(feed, {w.article(feed)});
    REQUIRE(w.centre.delivered.size() == 4);
    CHECK_FALSE(w.centre.delivered.last().quiet);
    CHECK(w.centre.delivered.last().identifier != w.centre.delivered.first().identifier);
}

TEST_CASE("quiet hours from 22:00 to 08:00 hold back every notification", "[notification_rules]") {
    struct Moment {
        QTime at;
        bool allowed;
    };
    const Moment moments[] = {{QTime(23, 0), false}, {QTime(2, 0), false},  {QTime(7, 0), false},
                              {QTime(22, 0), false}, {QTime(7, 59), false}, {QTime(8, 0), true},
                              {QTime(9, 0), true},   {QTime(21, 59), true}};
    for (const Moment& moment : moments) {
        INFO(moment.at.toString().toStdString());
        CHECK(NotificationService::isInQuietHours(moment.at, QStringLiteral("22:00"),
                                                  QStringLiteral("08:00"))
              != moment.allowed);

        World w;
        w.quietHours();
        w.clock = moment.at;
        const qint64 feed = w.feed();
        w.commit(feed, {w.article(feed)});
        CHECK(w.centre.delivered.size() == (moment.allowed ? 1 : 0));
    }
}

TEST_CASE("a muted feed stays silent unless a rule asks, and never in quiet hours",
          "[notification_rules]") {
    World w;
    const qint64 muted = w.feed(false);
    w.commit(muted, {w.article(muted)});
    CHECK(w.centre.delivered.isEmpty());

    const qint64 matched = w.article(muted);
    w.commit(muted, {matched}, {matched});
    REQUIRE(w.centre.delivered.size() == 1);
    CHECK(w.centre.delivered.first().deepLinkUrl
          == QStringLiteral("tide://article/%1").arg(matched));

    w.quietHours();
    w.clock = QTime(23, 0);
    const qint64 atNight = w.article(muted);
    w.commit(muted, {atNight}, {atNight});
    w.service.lateRuleNotification({atNight});
    w.settle();
    CHECK(w.centre.delivered.size() == 1);
}

}  // namespace tide
