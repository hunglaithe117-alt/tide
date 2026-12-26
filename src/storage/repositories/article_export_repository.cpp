#include "storage/repositories/article_export_repository.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>

#include "storage/repositories/statement.h"

namespace tide::storage {
namespace {

QString jsonIds(const QVector<qint64>& ids) {
    QJsonArray array;
    for (const qint64 id : ids) array.append(id);
    return QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
}

}  // namespace

ArticleExportRepository::ArticleExportRepository(Database& db) : db_(db) {}

std::optional<StorageError> ArticleExportRepository::load(const QVector<qint64>& ids,
                                                          int maxTextLength,
                                                          QVector<ExportArticle>* out) {
    const QString list = jsonIds(ids);

    QHash<qint64, QStringList> tags;
    {
        Statement statement(db_,
                            "SELECT link.article_id, t.name FROM article_tag link "
                            "JOIN tag t ON t.id = link.tag_id "
                            "WHERE link.article_id IN (SELECT value FROM json_each(?1)) "
                            "ORDER BY t.name COLLATE NOCASE, t.id",
                            "article export tags");
        if (auto failure = statement.failure()) return failure;
        if (auto failure = statement.bind(1, list)) return failure;
        while (true) {
            bool row = false;
            if (auto failure = statement.step(&row)) return failure;
            if (!row) break;
            tags[statement.integer64(0)].append(statement.text(1));
        }
    }

    Statement statement(
        db_,
        "SELECT a.id, a.feed_id, COALESCE(NULLIF(f.custom_title, ''), f.title), f.site_url, "
        "f.notify_new, a.guid, a.url, a.title, a.author, "
        "substr(COALESCE(NULLIF(a.summary, ''), a.content_text, ''), 1, ?2), "
        "a.published_at, a.fetched_at, a.note, a.is_read, a.is_starred, a.is_hidden, "
        "a.notified_at IS NOT NULL "
        "FROM json_each(?1) wanted JOIN article a ON a.id = wanted.value "
        "JOIN feed f ON f.id = a.feed_id ORDER BY wanted.key",
        "article export");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, list)) return failure;
    if (auto failure = statement.bind(2, maxTextLength)) return failure;
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        ExportArticle article;
        article.id = statement.integer64(0);
        article.feedId = statement.integer64(1);
        article.feedTitle = statement.text(2);
        article.feedSiteUrl = statement.text(3);
        article.feedNotifies = statement.boolean(4);
        article.guid = statement.text(5);
        article.url = statement.text(6);
        article.title = statement.text(7);
        article.author = statement.text(8);
        article.text = statement.text(9);
        article.publishedAt = statement.integer64(10);
        article.fetchedAt = statement.integer64(11);
        article.note = statement.text(12);
        article.isRead = statement.boolean(13);
        article.isStarred = statement.boolean(14);
        article.isHidden = statement.boolean(15);
        article.notified = statement.boolean(16);
        article.tags = tags.value(article.id);
        out->append(article);
    }
}

std::optional<StorageError> ArticleExportRepository::markNotified(const QVector<qint64>& ids,
                                                                  qint64 now) {
    Statement statement(db_,
                        "UPDATE article SET notified_at = ?1 "
                        "WHERE id IN (SELECT value FROM json_each(?2))",
                        "article notified");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, now)) return failure;
    if (auto failure = statement.bind(2, jsonIds(ids))) return failure;
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> ArticleExportRepository::topUnread(qint64 since, int perFeed, int limit,
                                                               QVector<qint64>* ids) {
    Statement statement(
        db_,
        "SELECT id FROM (SELECT id, published_at, row_number() OVER "
        "(PARTITION BY feed_id ORDER BY published_at DESC, id DESC) AS place "
        "FROM article WHERE is_read = 0 AND is_hidden = 0 AND fetched_at >= ?1) "
        "WHERE place <= ?2 ORDER BY published_at DESC, id DESC LIMIT ?3",
        "top unread");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, since)) return failure;
    if (auto failure = statement.bind(2, perFeed)) return failure;
    if (auto failure = statement.bind(3, limit)) return failure;
    while (true) {
        bool row = false;
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        ids->append(statement.integer64(0));
    }
}

}  // namespace tide::storage
