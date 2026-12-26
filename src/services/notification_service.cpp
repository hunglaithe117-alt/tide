#include "services/notification_service.h"

#include <QDateTime>
#include <QSet>

#include <algorithm>

#include "core/search_query.h"
#include "platform/interfaces/notification_bridge.h"
#include "services/settings_store.h"
#include "storage/repositories/article_export_repository.h"
#include "storage/repositories/saved_search_repository.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

// One notification for one article, or one that counts several of the same feed.
platform::PlatformNotification feedNotification(const QVector<storage::ExportArticle>& group,
                                                qint64 feedId, const QString& identifier) {
    platform::PlatformNotification n;
    n.feedId = feedId;
    n.title = group.first().feedTitle;
    n.identifier = identifier;
    if (group.size() == 1) {
        const storage::ExportArticle& a = group.first();
        n.body = a.title;
        n.deepLinkUrl = QStringLiteral("tide://article/%1").arg(a.id);
    } else {
        n.body = NotificationService::tr("%1 new articles").arg(group.size());
        n.deepLinkUrl = QStringLiteral("tide://feed/%1").arg(feedId);
    }
    return n;
}

QString burstIdentifier(qint64 feedId, qint64 openedAt) {
    return QStringLiteral("feed-%1-%2").arg(feedId).arg(openedAt);
}

void markNotified(storage::StorageEngine& engine,
                  const QVector<storage::ExportArticle>& articles, qint64 now) {
    if (articles.isEmpty()) return;
    QVector<qint64> ids;
    ids.reserve(articles.size());
    for (const storage::ExportArticle& a : articles) ids.append(a.id);
    engine.submit(storage::StoragePriority::Background,
                  [ids, now](storage::StorageContext& ctx) {
                      storage::ArticleExportRepository(ctx.db).markNotified(ids, now);
                      return true;
                  });
}

struct NotifyBatch {
    QVector<storage::ExportArticle> articles;
    // Saved search alerts: (searchName, matching articles).
    QVector<QPair<QString, QVector<storage::ExportArticle>>> searchAlerts;
};

}  // namespace

NotificationService::NotificationService(storage::StorageEngine& engine,
                                         const SettingsStore& settings,
                                         platform::INotificationBridge* bridge, QObject* parent)
    : QObject(parent),
      engine_(engine),
      settings_(settings),
      bridge_(bridge),
      nowEpoch_([] { return QDateTime::currentSecsSinceEpoch(); }),
      localTime_([] { return QTime::currentTime(); }) {
    if (bridge_ != nullptr) {
        connect(bridge_, &platform::INotificationBridge::notificationActivated, this,
                &NotificationService::deepLinkActivated);
    }
    connect(&settings_, &SettingsStore::settingChanged, this, [this](const QString& key) {
        if (key == QLatin1String("notifications.enabled")) requestAuthorizationIfEnabled();
    });
}

NotificationService::~NotificationService() {
    *alive_ = false;
}

void NotificationService::setClock(std::function<qint64()> nowEpoch,
                                   std::function<QTime()> localTime) {
    if (nowEpoch) nowEpoch_ = std::move(nowEpoch);
    if (localTime) localTime_ = std::move(localTime);
}

void NotificationService::requestAuthorizationIfEnabled() {
    if (bridge_ != nullptr && settings_.value(QStringLiteral("notifications.enabled")).toBool()) {
        bridge_->requestAuthorization();
    }
}

void NotificationService::announce(qint64 feedId, const QVector<storage::ExportArticle>& fresh,
                                   qint64 now) {
    markNotified(engine_, fresh, now);
    Burst& burst = bursts_[feedId];
    const bool open = !burst.ids.isEmpty() && now - burst.openedAt < kPerFeedCooldownSecs;
    if (!open) burst = Burst{now, {}};
    for (const storage::ExportArticle& a : fresh) {
        if (!burst.ids.contains(a.id)) burst.ids.append(a.id);
    }
    const QString identifier = burstIdentifier(feedId, burst.openedAt);
    if (!open) {
        bridge_->deliver(feedNotification(fresh, feedId, identifier));
        return;
    }
    engine_
        .submit(storage::StoragePriority::Background,
                [ids = burst.ids](storage::StorageContext& ctx) {
                    QVector<storage::ExportArticle> articles;
                    storage::ArticleExportRepository(ctx.db).load(ids, 200, &articles);
                    return articles;
                })
        .then(this, [this, alive = alive_, feedId,
                     identifier](const QVector<storage::ExportArticle>& articles) {
            if (!*alive || !notificationsAllowed()) return;
            // Some may have been read, hidden or muted since they were announced.
            QVector<storage::ExportArticle> unseen;
            for (const storage::ExportArticle& a : articles) {
                if (!a.isRead && !a.isHidden && a.feedNotifies) unseen.append(a);
            }
            if (unseen.isEmpty()) return;
            platform::PlatformNotification n = feedNotification(unseen, feedId, identifier);
            n.quiet = true;
            bridge_->deliver(n);
        });
}

bool NotificationService::isInQuietHours(const QTime& now, const QString& startHHMM,
                                         const QString& endHHMM) {
    const QTime start = QTime::fromString(startHHMM, QStringLiteral("HH:mm"));
    const QTime end = QTime::fromString(endHHMM, QStringLiteral("HH:mm"));
    if (!now.isValid() || !start.isValid() || !end.isValid() || start == end) return false;
    if (start < end) {
        return now >= start && now < end;
    }
    // Overnight window, e.g. 22:00 to 07:00.
    return now >= start || now < end;
}

bool NotificationService::notificationsAllowed() const {
    if (bridge_ == nullptr) return false;
    if (!settings_.value(QStringLiteral("notifications.enabled")).toBool()) return false;
    if (settings_.value(QStringLiteral("notifications.quiet_hours_enabled")).toBool()) {
        const QString start = settings_.value(QStringLiteral("notifications.quiet_start")).toString();
        const QString end = settings_.value(QStringLiteral("notifications.quiet_end")).toString();
        if (isInQuietHours(localTime_(), start, end)) return false;
    }
    return true;
}

void NotificationService::articlesCommitted(const PostIngestEvent& event) {
    if (event.firstImport || (event.insertedIds.isEmpty() && event.ruleNotifyIds.isEmpty())) return;
    if (!notificationsAllowed()) return;
    processArticles(event.feedId, event.insertedIds, event.ruleNotifyIds,
                    !event.insertedIds.isEmpty());
}

void NotificationService::lateRuleNotification(const QVector<qint64>& articleIds) {
    if (articleIds.isEmpty() || !notificationsAllowed()) return;
    processArticles(0, {}, articleIds, false);
}

void NotificationService::processArticles(qint64 feedId, const QVector<qint64>& regularIds,
                                          const QVector<qint64>& ruleIds,
                                          bool checkSavedSearches) {
    const qint64 now = nowEpoch_();
    QVector<qint64> allIds;
    allIds.reserve(regularIds.size() + ruleIds.size());
    QSet<qint64> seen;
    for (const qint64 id : ruleIds) {
        if (!seen.contains(id)) {
            seen.insert(id);
            allIds.append(id);
        }
    }
    for (const qint64 id : regularIds) {
        if (!seen.contains(id)) {
            seen.insert(id);
            allIds.append(id);
        }
    }
    if (allIds.isEmpty()) return;

    const QSet<qint64> ruleSet(ruleIds.cbegin(), ruleIds.cend());
    engine_
        .submit(storage::StoragePriority::Background,
                [allIds, regularIds, checkSavedSearches, now](storage::StorageContext& ctx)
                    -> NotifyBatch {
                    NotifyBatch batch;
                    storage::ArticleExportRepository repo(ctx.db);
                    repo.load(allIds, 200, &batch.articles);

                    if (checkSavedSearches && !regularIds.isEmpty()) {
                        storage::SavedSearchRepository searches(ctx.db);
                        QVector<storage::SavedSearch> all;
                        if (!searches.list(&all)) {
                            storage::DatabaseNameResolver resolver;
                            resolver.load(ctx.db);
                            for (const storage::SavedSearch& ss : all) {
                                if (!ss.notify) continue;
                                core::SearchParseContext pctx;
                                pctx.now = now;
                                pctx.resolver = &resolver;
                                const core::SearchQuery parsed =
                                    core::parseSearchQuery(ss.query, pctx);
                                QVector<qint64> matched;
                                if (!searches.matchingArticles(parsed, regularIds, 50, &matched)
                                    && !matched.isEmpty()) {
                                    QVector<storage::ExportArticle> matchedArticles;
                                    if (!repo.load(matched, 200, &matchedArticles)
                                        && !matchedArticles.isEmpty()) {
                                        batch.searchAlerts.append({ss.name, matchedArticles});
                                    }
                                }
                            }
                        }
                    }
                    return batch;
                })
        .then(this, [this, alive = alive_, feedId, ruleSet](const NotifyBatch& batch) {
            if (!*alive || !notificationsAllowed()) return;

            const qint64 now = nowEpoch_();
            QVector<storage::ExportArticle> ruleEligible;
            QVector<storage::ExportArticle> regularEligible;
            for (const storage::ExportArticle& a : batch.articles) {
                if (a.isRead || a.isHidden || a.notified) continue;
                if (ruleSet.contains(a.id)) {
                    ruleEligible.append(a);
                } else if (a.feedNotifies) {
                    regularEligible.append(a);
                }
            }

            // Rule notifications bypass per-feed mute and the once-in-15-minutes limit, and do not
            // start that limit for unrelated articles.
            if (!ruleEligible.isEmpty()) {
                const qint64 ruleFeedId = feedId != 0 ? feedId : ruleEligible.first().feedId;
                const QString identifier =
                    ruleEligible.size() == 1
                        ? QStringLiteral("article-%1").arg(ruleEligible.first().id)
                        : QStringLiteral("rule-%1-%2").arg(ruleFeedId).arg(now);
                bridge_->deliver(feedNotification(ruleEligible, ruleFeedId, identifier));
                markNotified(engine_, ruleEligible, now);
            }

            if (!regularEligible.isEmpty()) {
                announce(feedId != 0 ? feedId : regularEligible.first().feedId, regularEligible,
                         now);
            }

            for (const auto& [searchName, matched] : batch.searchAlerts) {
                QVector<storage::ExportArticle> visible;
                for (const storage::ExportArticle& a : matched) {
                    if (!a.isRead && !a.isHidden) visible.append(a);
                }
                if (visible.isEmpty()) continue;
                platform::PlatformNotification n;
                n.feedId = visible.first().feedId;
                n.identifier =
                    QStringLiteral("search-%1-%2").arg(searchName, QString::number(now));
                n.title = tr("Search alert: %1").arg(searchName);
                n.body = visible.size() == 1 ? visible.first().title
                                             : tr("%1 matching articles").arg(visible.size());
                n.deepLinkUrl = visible.size() == 1
                                    ? QStringLiteral("tide://article/%1").arg(visible.first().id)
                                    : QStringLiteral("tide://search/%1").arg(searchName);
                bridge_->deliver(n);
            }
        });
}

}  // namespace tide::services
