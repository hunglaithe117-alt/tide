#include "storage/repositories/sync_repository.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <array>
#include <utility>

#include "core/url.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/statement.h"
#include "storage/repositories/transaction.h"

namespace tide::storage {
namespace {

constexpr qint64 kWaitingLifetimeSeconds = 14LL * 24 * 3600;

constexpr std::array<const char*, 7> kOpNames{"read",      "unread",      "star",  "unstar",
                                              "subscribe", "unsubscribe", "folder"};

QString opName(SyncOp op) {
    return QString::fromLatin1(kOpNames.at(static_cast<std::size_t>(op)));
}

SyncOp opFromName(const QString& name) {
    for (std::size_t i = 0; i < kOpNames.size(); ++i) {
        if (name == QLatin1String(kOpNames.at(i))) return static_cast<SyncOp>(i);
    }
    return SyncOp::Read;  // The table's CHECK constraint rules this out.
}

QString toText(const QJsonArray& array) {
    return QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
}

QJsonArray toArray(const QString& text) {
    return QJsonDocument::fromJson(text.toUtf8()).array();
}

QString itemKey(qint64 articleId) { return QStringLiteral("item/%1").arg(articleId); }

// Some servers send titles and links HTML-escaped, others do not.
QString comparable(QString text) {
    text.replace(QLatin1String("&lt;"), QLatin1String("<"));
    text.replace(QLatin1String("&gt;"), QLatin1String(">"));
    text.replace(QLatin1String("&quot;"), QLatin1String("\""));
    text.replace(QLatin1String("&#039;"), QLatin1String("'"));
    text.replace(QLatin1String("&amp;"), QLatin1String("&"));
    return text.simplified();
}

// Kinds whose `url` is a feed another reader can fetch as well.
bool isSyncable(tide::SourceKind kind) {
    switch (kind) {
        case tide::SourceKind::Rss:
        case tide::SourceKind::YouTube:
        case tide::SourceKind::Mastodon:
        case tide::SourceKind::Bluesky:
        case tide::SourceKind::GoogleNews:
            return true;
        case tide::SourceKind::Telegram:
        case tide::SourceKind::HtmlScrape:
        case tide::SourceKind::Imap:
            return false;
    }
    return false;
}

struct ItemRow {
    QString key;
    qint64 articleId = 0;
    QString remoteId;
    int lastRead = -1;
    int lastStarred = -1;
    QString guid;
    bool articleExists = false;
    tide::ArticleListItem article;  // isRead and isStarred only.
    qint64 readAt = 0;
};

std::optional<StorageError> loadItemRows(Database& db, const QString& after, int limit,
                                         QVector<ItemRow>* out, QString* next) {
    Statement statement(
        db,
        "SELECT s.key, s.value, a.guid, a.is_read, a.is_starred, a.read_at FROM sync_state s "
        "LEFT JOIN article a ON a.id = CAST(substr(s.key, 6) AS INTEGER) "
        "WHERE s.key > ?1 AND s.key >= 'item/' AND s.key < 'item0' ORDER BY s.key LIMIT ?2",
        "sync item rows");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, after.isNull() ? QStringLiteral("") : after)) {
        return failure;
    }
    if (auto failure = statement.bind(2, limit)) return failure;
    bool row = false;
    while (true) {
        if (auto failure = statement.step(&row)) return failure;
        if (!row) break;
        ItemRow item;
        item.key = statement.text(0);
        item.articleId = item.key.mid(5).toLongLong();
        const QJsonArray value = toArray(statement.text(1));
        item.remoteId = value.at(0).toString();
        item.lastRead = value.at(1).toInt(-1);
        item.lastStarred = value.at(2).toInt(-1);
        item.guid = value.at(3).toString();
        // SQLite may give a deleted article's id to a new one; the guid tells them apart.
        item.articleExists = !statement.isNull(2) && statement.text(2) == item.guid;
        item.article.isRead = statement.boolean(3);
        item.article.isStarred = statement.boolean(4);
        item.readAt = statement.integer64(5);
        out->append(item);
    }
    *next = out->size() < limit ? QString() : out->last().key;
    return std::nullopt;
}

}  // namespace

// A feed both sides know, or knew.
struct SyncRepository::FeedLink {
    QString urlKey;
    QString streamId;
    QString label;
    qint64 feedId = 0;
    qint64 feedCreatedAt = 0;
};

struct SyncRepository::LocalFeed {
    tide::Feed feed;
    QString label;
};

SyncReadState newestReadWins(const SyncReadState& local, const SyncReadState& remote) {
    if (!remote.read) return local;
    if (!local.read) return remote;
    return local.readAt >= remote.readAt ? local : remote;
}

SyncRepository::SyncRepository(Database& db) : db_(db) {}

std::optional<StorageError> SyncRepository::execute(const char* sql,
                                                    const QVector<QVariant>& binds,
                                                    const char* context) {
    Statement statement(db_, sql, context);
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bindAll(binds)) return failure;
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> SyncRepository::value(const QString& key, QString* out) {
    out->clear();
    Statement statement(db_, "SELECT value FROM sync_state WHERE key = ?1", "sync value");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, key)) return failure;
    bool row = false;
    if (auto failure = statement.step(&row)) return failure;
    if (row) *out = statement.text(0);
    return std::nullopt;
}

std::optional<StorageError> SyncRepository::setValue(const QString& key, const QString& value) {
    return execute(
        "INSERT INTO sync_state (key, value) VALUES (?1, ?2) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value",
        {key, value.isNull() ? QStringLiteral("") : value}, "sync set value");
}

std::optional<StorageError> SyncRepository::removeValue(const QString& key) {
    return execute("DELETE FROM sync_state WHERE key = ?1", {key}, "sync remove value");
}

std::optional<StorageError> SyncRepository::useAccount(const QString& account) {
    QString current;
    if (auto failure = value(QStringLiteral("account"), &current)) return failure;
    if (current == account) return std::nullopt;
    Transaction transaction(db_, "sync account");
    if (auto failure = transaction.failure()) return failure;
    if (auto failure = execute("DELETE FROM sync_dirty", {}, "sync clear queue")) return failure;
    if (auto failure = execute("DELETE FROM sync_state", {}, "sync clear state")) return failure;
    if (auto failure = setValue(QStringLiteral("account"), account)) return failure;
    return transaction.commit();
}

std::optional<StorageError> SyncRepository::pendingCount(int* count) {
    Statement statement(db_, "SELECT COUNT(*) FROM sync_dirty", "sync pending count");
    if (auto failure = statement.failure()) return failure;
    bool row = false;
    if (auto failure = statement.step(&row)) return failure;
    *count = statement.integer(0);
    return std::nullopt;
}

std::optional<StorageError> SyncRepository::nextBatch(int limit, QVector<SyncChange>* out) {
    // A change to an article the server has no id for waits until the article is linked.
    Statement statement(
        db_,
        "SELECT d.id, d.op, d.article_id, d.target_url, d.payload_json, s.value "
        "FROM sync_dirty d LEFT JOIN sync_state s ON s.key = 'item/' || d.article_id "
        "WHERE (d.article_id IS NULL OR s.key IS NOT NULL) AND d.op = ("
        "  SELECT d2.op FROM sync_dirty d2 LEFT JOIN sync_state s2 "
        "  ON s2.key = 'item/' || d2.article_id "
        "  WHERE d2.article_id IS NULL OR s2.key IS NOT NULL ORDER BY d2.id LIMIT 1) "
        "ORDER BY d.id LIMIT ?1",
        "sync next batch");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, limit)) return failure;
    bool row = false;
    while (true) {
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        SyncChange change;
        change.id = statement.integer64(0);
        change.op = opFromName(statement.text(1));
        change.articleId = statement.integer64(2);
        change.remoteId = toArray(statement.text(5)).at(0).toString();
        change.feedUrl = statement.text(3);
        const QJsonObject payload =
            QJsonDocument::fromJson(statement.text(4).toUtf8()).object();
        change.urlKey = payload.value(QStringLiteral("key")).toString();
        change.streamId = payload.value(QStringLiteral("stream")).toString();
        change.title = payload.value(QStringLiteral("title")).toString();
        change.label = payload.value(QStringLiteral("label")).toString();
        change.oldLabel = payload.value(QStringLiteral("old_label")).toString();
        out->append(change);
    }
}

std::optional<StorageError> SyncRepository::markPushed(const QVector<SyncChange>& changes) {
    Transaction transaction(db_, "sync mark pushed");
    if (auto failure = transaction.failure()) return failure;
    for (const SyncChange& change : changes) {
        // By id: a newer change to the same article has another id and stays queued.
        if (auto failure = execute("DELETE FROM sync_dirty WHERE id = ?1", {change.id},
                                   "sync delete pushed")) {
            return failure;
        }
        switch (change.op) {
            case SyncOp::Read:
            case SyncOp::Unread:
                if (auto failure = execute(
                        "UPDATE sync_state SET value = json_set(value, '$[1]', ?2) WHERE key = ?1",
                        {itemKey(change.articleId), change.op == SyncOp::Read ? 1 : 0},
                        "sync pushed read")) {
                    return failure;
                }
                break;
            case SyncOp::Star:
            case SyncOp::Unstar:
                if (auto failure = execute(
                        "UPDATE sync_state SET value = json_set(value, '$[2]', ?2) WHERE key = ?1",
                        {itemKey(change.articleId), change.op == SyncOp::Star ? 1 : 0},
                        "sync pushed star")) {
                    return failure;
                }
                break;
            case SyncOp::Subscribe: {
                tide::Feed feed;
                bool found = false;
                if (auto failure = FeedRepository(db_).byUrlKey(change.urlKey, &feed, &found)) {
                    return failure;
                }
                // The next subscription list replaces this id with the server's own.
                if (found) {
                    if (auto failure = writeFeedLink({change.urlKey,
                                                      QStringLiteral("feed/") + change.feedUrl,
                                                      change.label, feed.id, feed.createdAt})) {
                        return failure;
                    }
                }
                break;
            }
            case SyncOp::Unsubscribe:
                if (auto failure = removeValue(QStringLiteral("feed/") + change.urlKey)) {
                    return failure;
                }
                break;
            case SyncOp::Folder:
                if (auto failure = execute(
                        "UPDATE sync_state SET value = json_set(value, '$[1]', ?2) WHERE key = ?1",
                        {QStringLiteral("feed/") + change.urlKey,
                         change.label.isNull() ? QStringLiteral("") : change.label},
                        "sync pushed folder")) {
                    return failure;
                }
                break;
        }
    }
    return transaction.commit();
}

std::optional<StorageError> SyncRepository::enqueueArticle(SyncOp op, qint64 articleId,
                                                           qint64 now) {
    const bool isRead = op == SyncOp::Read || op == SyncOp::Unread;
    // Only the last word counts: read then unread is just unread.
    if (auto failure = execute("DELETE FROM sync_dirty WHERE article_id = ?1 AND op IN (?2, ?3)",
                               {articleId, opName(isRead ? SyncOp::Read : SyncOp::Star),
                                opName(isRead ? SyncOp::Unread : SyncOp::Unstar)},
                               "sync replace change")) {
        return failure;
    }
    return execute("INSERT INTO sync_dirty (article_id, op, created_at) VALUES (?1, ?2, ?3)",
                   {articleId, opName(op), now}, "sync enqueue article");
}

std::optional<StorageError> SyncRepository::enqueueFeed(const SyncChange& change, qint64 now) {
    if (auto failure = execute(
            "DELETE FROM sync_dirty WHERE article_id IS NULL "
            "AND json_extract(payload_json, '$.key') = ?1 AND op IN (?2, ?3, ?4)",
            {change.urlKey, opName(change.op),
             opName(change.op == SyncOp::Unsubscribe ? SyncOp::Subscribe : change.op),
             opName(change.op == SyncOp::Unsubscribe ? SyncOp::Folder : change.op)},
            "sync replace feed change")) {
        return failure;
    }
    const QJsonObject payload{{QStringLiteral("key"), change.urlKey},
                              {QStringLiteral("stream"), change.streamId},
                              {QStringLiteral("title"), change.title},
                              {QStringLiteral("label"), change.label},
                              {QStringLiteral("old_label"), change.oldLabel}};
    return execute(
        "INSERT INTO sync_dirty (op, target_url, payload_json, created_at) "
        "VALUES (?1, ?2, ?3, ?4)",
        {opName(change.op), change.feedUrl.isEmpty() ? change.urlKey : change.feedUrl,
         QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact)), now},
        "sync enqueue feed");
}

std::optional<StorageError> SyncRepository::collectArticleChanges(const QString& after, int limit,
                                                                  qint64 now, QString* next) {
    Transaction transaction(db_, "sync collect articles");
    if (auto failure = transaction.failure()) return failure;
    QVector<ItemRow> rows;
    if (auto failure = loadItemRows(db_, after, limit, &rows, next)) return failure;
    for (const ItemRow& row : std::as_const(rows)) {
        if (!row.articleExists) {
            if (auto failure = removeValue(row.key)) return failure;
            continue;
        }
        if (row.lastRead >= 0 && row.article.isRead != (row.lastRead == 1)) {
            if (auto failure = enqueueArticle(row.article.isRead ? SyncOp::Read : SyncOp::Unread,
                                              row.articleId, now)) {
                return failure;
            }
        }
        if (row.lastStarred >= 0 && row.article.isStarred != (row.lastStarred == 1)) {
            if (auto failure = enqueueArticle(
                    row.article.isStarred ? SyncOp::Star : SyncOp::Unstar, row.articleId, now)) {
                return failure;
            }
        }
    }
    return transaction.commit();
}

std::optional<StorageError> SyncRepository::feedLinks(QVector<FeedLink>* out) {
    Statement statement(db_,
                        "SELECT key, value FROM sync_state "
                        "WHERE key >= 'feed/' AND key < 'feed0' ORDER BY key",
                        "sync feed links");
    if (auto failure = statement.failure()) return failure;
    bool row = false;
    while (true) {
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        const QJsonArray value = toArray(statement.text(1));
        out->append(FeedLink{statement.text(0).mid(5), value.at(0).toString(),
                             value.at(1).toString(), value.at(2).toInteger(),
                             value.at(3).toInteger()});
    }
}

std::optional<StorageError> SyncRepository::writeFeedLink(const FeedLink& link) {
    return setValue(QStringLiteral("feed/") + link.urlKey,
                    toText({link.streamId, link.label, link.feedId, link.feedCreatedAt}));
}

std::optional<StorageError> SyncRepository::localFeeds(QVector<LocalFeed>* out) {
    QVector<tide::Feed> feeds;
    if (auto failure = FeedRepository(db_).list(&feeds)) return failure;
    QVector<tide::Folder> folders;
    if (auto failure = FolderRepository(db_).list(&folders)) return failure;
    QHash<qint64, QString> names;
    for (const tide::Folder& folder : std::as_const(folders)) names.insert(folder.id, folder.name);
    for (const tide::Feed& feed : std::as_const(feeds)) {
        out->append({feed, feed.folderId ? names.value(*feed.folderId) : QString()});
    }
    return std::nullopt;
}

std::optional<StorageError> SyncRepository::collectFeedChanges(qint64 now) {
    Transaction transaction(db_, "sync collect feeds");
    if (auto failure = transaction.failure()) return failure;
    QVector<FeedLink> links;
    QVector<LocalFeed> feeds;
    if (auto failure = feedLinks(&links)) return failure;
    if (auto failure = localFeeds(&feeds)) return failure;
    QHash<qint64, LocalFeed> byId;
    for (const LocalFeed& local : std::as_const(feeds)) byId.insert(local.feed.id, local);

    for (FeedLink& link : links) {
        const auto local = byId.constFind(link.feedId);
        SyncChange change;
        change.urlKey = link.urlKey;
        change.streamId = link.streamId;
        // created_at guards against an id that was given to a newer feed.
        if (local == byId.constEnd() || local->feed.createdAt != link.feedCreatedAt) {
            change.op = SyncOp::Unsubscribe;
            if (auto failure = enqueueFeed(change, now)) return failure;
            continue;
        }
        if (local->feed.urlKey != link.urlKey) {
            // The feed moved to a new address. The server follows the same redirect on its own.
            if (auto failure = removeValue(QStringLiteral("feed/") + link.urlKey)) return failure;
            link.urlKey = local->feed.urlKey;
            change.urlKey = link.urlKey;
            if (auto failure = writeFeedLink(link)) return failure;
        }
        if (local->label != link.label) {
            change.op = SyncOp::Folder;
            change.feedUrl = local->feed.url;
            change.label = local->label;
            change.oldLabel = link.label;
            if (auto failure = enqueueFeed(change, now)) return failure;
        }
    }
    return transaction.commit();
}

std::optional<StorageError> SyncRepository::pendingFeedOps(QSet<QString>* unsubscribes,
                                                           QSet<QString>* others) {
    Statement statement(db_,
                        "SELECT op, json_extract(payload_json, '$.key') FROM sync_dirty "
                        "WHERE article_id IS NULL",
                        "sync pending feeds");
    if (auto failure = statement.failure()) return failure;
    bool row = false;
    while (true) {
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        const bool leaving = opFromName(statement.text(0)) == SyncOp::Unsubscribe;
        (leaving ? unsubscribes : others)->insert(statement.text(1));
    }
}

std::optional<StorageError> SyncRepository::folderNamed(const QString& name, qint64 now,
                                                        std::optional<qint64>* id) {
    id->reset();
    if (name.isEmpty()) return std::nullopt;
    QVector<tide::Folder> folders;
    if (auto failure = FolderRepository(db_).list(&folders)) return failure;
    for (const tide::Folder& folder : std::as_const(folders)) {
        if (folder.name.compare(name, Qt::CaseInsensitive) != 0) continue;
        // Several folders may share a name at different levels; the top one is the best guess.
        if (!id->has_value() || !folder.parentId) *id = folder.id;
    }
    if (id->has_value()) return std::nullopt;
    tide::Folder folder;
    folder.name = name;
    folder.position = static_cast<int>(folders.size());
    folder.createdAt = now;
    qint64 created = 0;
    if (auto failure = FolderRepository(db_).insert(folder, &created)) return failure;
    *id = created;
    return std::nullopt;
}

std::optional<StorageError> SyncRepository::mergeSubscriptions(
    const QVector<SyncSubscription>& remote, qint64 now, bool* feedsChanged) {
    *feedsChanged = false;
    Transaction transaction(db_, "sync merge subscriptions");
    if (auto failure = transaction.failure()) return failure;

    QVector<FeedLink> links;
    QVector<LocalFeed> feeds;
    QSet<QString> leaving;
    QSet<QString> queued;
    if (auto failure = feedLinks(&links)) return failure;
    if (auto failure = localFeeds(&feeds)) return failure;
    if (auto failure = pendingFeedOps(&leaving, &queued)) return failure;
    QHash<QString, FeedLink> linkByKey;
    for (const FeedLink& link : std::as_const(links)) linkByKey.insert(link.urlKey, link);
    QHash<QString, LocalFeed> localByKey;
    for (const LocalFeed& local : std::as_const(feeds)) localByKey.insert(local.feed.urlKey, local);

    const auto moveFeed = [&](qint64 feedId, const QString& label) -> std::optional<StorageError> {
        std::optional<qint64> folderId;
        if (auto failure = folderNamed(label, now, &folderId)) return failure;
        *feedsChanged = true;
        return execute("UPDATE feed SET folder_id = ?1, updated_at = ?2 WHERE id = ?3",
                       {folderId ? QVariant(*folderId) : QVariant(), now, feedId},
                       "sync move feed");
    };

    QSet<QString> remoteKeys;
    for (const SyncSubscription& subscription : remote) {
        const QString key = core::canonicalUrlKey(subscription.url);
        if (key.isEmpty() || remoteKeys.contains(key)) continue;
        remoteKeys.insert(key);
        if (leaving.contains(key)) continue;

        const auto local = localByKey.constFind(key);
        const auto known = linkByKey.constFind(key);
        if (local == localByKey.constEnd()) {
            // A known feed that is gone here was deleted by the user after the last look.
            if (known != linkByKey.constEnd()) continue;
            tide::Feed feed;
            feed.url = subscription.url;
            feed.urlKey = key;
            feed.title = subscription.title.isEmpty() ? subscription.url : subscription.title;
            feed.siteUrl = subscription.siteUrl;
            feed.createdAt = now;
            feed.updatedAt = now;
            if (auto failure = folderNamed(subscription.label, now, &feed.folderId)) return failure;
            qint64 id = 0;
            if (auto failure = FeedRepository(db_).insert(feed, &id)) return failure;
            *feedsChanged = true;
            if (auto failure =
                    writeFeedLink({key, subscription.streamId, subscription.label, id, now})) {
                return failure;
            }
            continue;
        }

        const qint64 feedId = local->feed.id;
        FeedLink link{key, subscription.streamId, subscription.label, feedId,
                      local->feed.createdAt};
        if (local->label != subscription.label) {
            // Both sides are compared with what they last agreed on. Without that, a folder
            // chosen on either side beats no folder, and Tide's beats the server's.
            const bool agreed = known != linkByKey.constEnd();
            const bool localChanged = agreed ? local->label != known->label
                                             : !local->label.isEmpty();
            if (localChanged || queued.contains(key)) {
                SyncChange change;
                change.op = SyncOp::Folder;
                change.feedUrl = local->feed.url;
                change.urlKey = key;
                change.streamId = subscription.streamId;
                change.label = local->label;
                change.oldLabel = subscription.label;
                if (auto failure = enqueueFeed(change, now)) return failure;
            } else if (auto failure = moveFeed(feedId, subscription.label)) {
                return failure;
            }
        }
        if (auto failure = writeFeedLink(link)) return failure;
    }

    for (const LocalFeed& local : std::as_const(feeds)) {
        const QString& key = local.feed.urlKey;
        // A linked feed the server no longer lists was removed there on purpose: it is neither
        // deleted here nor pushed back.
        if (remoteKeys.contains(key) || linkByKey.contains(key) || queued.contains(key)
            || !isSyncable(local.feed.sourceKind)
            || core::canonicalUrlKey(local.feed.url).isEmpty()) {
            continue;
        }
        SyncChange change;
        change.op = SyncOp::Subscribe;
        change.feedUrl = local.feed.url;
        change.urlKey = key;
        change.title = local.feed.displayTitle();
        change.label = local.label;
        if (auto failure = enqueueFeed(change, now)) return failure;
    }
    return transaction.commit();
}

std::optional<StorageError> SyncRepository::linkItems(const QVector<SyncItem>& items, qint64 now) {
    if (items.isEmpty()) return std::nullopt;
    Transaction transaction(db_, "sync link items");
    if (auto failure = transaction.failure()) return failure;
    QVector<FeedLink> links;
    if (auto failure = feedLinks(&links)) return failure;
    QHash<QString, qint64> feedByStream;
    for (const FeedLink& link : std::as_const(links)) feedByStream.insert(link.streamId, link.feedId);

    struct Candidates {
        QSet<QString> linked;  // Remote ids that already have their article.
        QHash<QString, qint64> byGuid;
        QHash<QString, qint64> byUrl;
        QHash<QString, qint64> byTitle;  // 0 when several articles share the title.
        QHash<qint64, QString> guids;
    };
    QHash<qint64, Candidates> byFeed;

    for (const SyncItem& item : items) {
        const qint64 feedId = feedByStream.value(item.streamId);
        // An item of a feed Tide does not have, such as one it was told to leave.
        if (feedId == 0 || item.remoteId.isEmpty()) continue;
        auto candidates = byFeed.find(feedId);
        if (candidates == byFeed.end()) {
            Candidates loaded;
            Statement statement(db_,
                                "SELECT a.id, a.guid, a.url, a.title, s.value FROM article a "
                                "LEFT JOIN sync_state s ON s.key = 'item/' || a.id "
                                "WHERE a.feed_id = ?1",
                                "sync link candidates");
            if (auto failure = statement.failure()) return failure;
            if (auto failure = statement.bind(1, feedId)) return failure;
            bool row = false;
            while (true) {
                if (auto failure = statement.step(&row)) return failure;
                if (!row) break;
                const qint64 id = statement.integer64(0);
                const QString guid = statement.text(1);
                const QJsonArray link = toArray(statement.text(4));
                if (!link.isEmpty() && link.at(3).toString() == guid) {
                    loaded.linked.insert(link.at(0).toString());
                    continue;
                }
                loaded.guids.insert(id, guid);
                loaded.byGuid.insert(guid, id);
                loaded.byUrl.insert(comparable(statement.text(2)), id);
                const QString title = comparable(statement.text(3));
                loaded.byTitle.insert(title, loaded.byTitle.contains(title) ? 0 : id);
            }
            loaded.byUrl.remove(QString());
            loaded.byTitle.remove(QString());
            candidates = byFeed.insert(feedId, loaded);
        }

        const QString waitKey = QStringLiteral("wait/") + item.remoteId;
        if (candidates->linked.contains(item.remoteId)) {
            if (auto failure = removeValue(waitKey)) return failure;
            continue;
        }
        const QString url = comparable(item.url);
        qint64 articleId = item.guid.isEmpty() ? 0 : candidates->byGuid.value(item.guid);
        if (articleId == 0 && !url.isEmpty()) articleId = candidates->byUrl.value(url);
        // Many feeds use the link as the guid.
        if (articleId == 0 && !url.isEmpty()) articleId = candidates->byGuid.value(url);
        if (articleId == 0) articleId = candidates->byTitle.value(comparable(item.title));
        if (articleId == 0 || !candidates->guids.contains(articleId)) {
            if (auto failure = execute(
                    "INSERT INTO sync_state (key, value) VALUES (?1, ?2) ON CONFLICT DO NOTHING",
                    {waitKey, toText({item.streamId, item.url, item.guid, item.title, now})},
                    "sync wait")) {
                return failure;
            }
            continue;
        }
        const QString guid = candidates->guids.take(articleId);
        candidates->linked.insert(item.remoteId);
        if (auto failure =
                setValue(itemKey(articleId), toText({item.remoteId, -1, -1, guid}))) {
            return failure;
        }
        if (auto failure = removeValue(waitKey)) return failure;
    }
    return transaction.commit();
}

std::optional<StorageError> SyncRepository::retryWaiting(const QString& after, int limit,
                                                         qint64 now, QString* next) {
    if (after.isEmpty()) {
        if (auto failure = execute(
                "DELETE FROM sync_state WHERE key >= 'wait/' AND key < 'wait0' "
                "AND json_extract(value, '$[4]') < ?1",
                {now - kWaitingLifetimeSeconds}, "sync expire waiting")) {
            return failure;
        }
    }
    QVector<SyncItem> items;
    QString lastKey;
    {
        Statement statement(db_,
                            "SELECT key, value FROM sync_state WHERE key > ?1 AND key >= 'wait/' "
                            "AND key < 'wait0' ORDER BY key LIMIT ?2",
                            "sync waiting");
        if (auto failure = statement.failure()) return failure;
        if (auto failure = statement.bind(1, after.isNull() ? QStringLiteral("") : after)) {
            return failure;
        }
        if (auto failure = statement.bind(2, limit)) return failure;
        bool row = false;
        while (true) {
            if (auto failure = statement.step(&row)) return failure;
            if (!row) break;
            lastKey = statement.text(0);
            const QJsonArray value = toArray(statement.text(1));
            items.append(SyncItem{lastKey.mid(5), value.at(0).toString(), value.at(1).toString(),
                                  value.at(2).toString(), value.at(3).toString()});
        }
    }
    *next = items.size() < limit ? QString() : lastKey;
    return linkItems(items, now);
}

std::optional<StorageError> SyncRepository::applyRemoteState(const SyncRemoteState& remote,
                                                             const QString& after, int limit,
                                                             qint64 now,
                                                             QVector<qint64>* changedIds,
                                                             QString* next) {
    Transaction transaction(db_, "sync apply state");
    if (auto failure = transaction.failure()) return failure;
    QVector<ItemRow> rows;
    if (auto failure = loadItemRows(db_, after, limit, &rows, next)) return failure;
    ArticleRepository articles(db_);
    for (const ItemRow& row : std::as_const(rows)) {
        if (!row.articleExists) continue;
        int lastRead = row.lastRead;
        int lastStarred = row.lastStarred;
        bool changed = false;

        const bool isUnread = remote.unread.contains(row.remoteId);
        // A local change made since the queue was filled is not known to the server yet.
        const bool readPending = lastRead >= 0 && row.article.isRead != (lastRead == 1);
        if ((isUnread || remote.unreadComplete) && !readPending) {
            const SyncReadState local{row.article.isRead, row.readAt};
            // The server does not say when; "now" is the moment Tide learned of it.
            const SyncReadState result =
                newestReadWins(local, {!isUnread, row.article.isRead ? 0 : now});
            if (result.read != local.read) {
                if (auto failure = articles.setRead(row.articleId, true, result.readAt)) {
                    return failure;
                }
                changed = true;
            }
            if (result.read && isUnread) {
                if (auto failure = enqueueArticle(SyncOp::Read, row.articleId, now)) return failure;
            }
            lastRead = isUnread ? 0 : 1;
        }

        const bool isStarred = remote.starred.contains(row.remoteId);
        const bool starPending = lastStarred >= 0 && row.article.isStarred != (lastStarred == 1);
        if ((isStarred || remote.starredComplete) && !starPending
            && isStarred != row.article.isStarred) {
            if (isStarred || lastStarred == 1) {
                if (auto failure = articles.setStarred(row.articleId, isStarred)) return failure;
                changed = true;
            } else if (auto failure = enqueueArticle(SyncOp::Star, row.articleId, now)) {
                // Starred here before the two were ever compared: neither side loses a star.
                return failure;
            }
        }
        if ((isStarred || remote.starredComplete) && !starPending) lastStarred = isStarred ? 1 : 0;

        if (changed) changedIds->append(row.articleId);
        if (lastRead != row.lastRead || lastStarred != row.lastStarred) {
            if (auto failure = setValue(
                    row.key, toText({row.remoteId, lastRead, lastStarred, row.guid}))) {
                return failure;
            }
        }
    }
    return transaction.commit();
}

}  // namespace tide::storage
