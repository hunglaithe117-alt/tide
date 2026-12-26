// Article rows as they leave the app: notifications, integrations, published files and CSV.
// Carries text only, never article HTML.
#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

#include "storage/database.h"

namespace tide::storage {

struct ExportArticle {
    qint64 id = 0;
    qint64 feedId = 0;
    QString feedTitle;
    QString feedSiteUrl;
    bool feedNotifies = true;  // feed.notify_new
    QString guid;
    QString url;
    QString title;
    QString author;
    QString text;  // The summary, else the body's plain text, cut to the requested length.
    qint64 publishedAt = 0;
    qint64 fetchedAt = 0;
    QStringList tags;  // By name.
    QString note;
    bool isRead = false;
    bool isStarred = false;
    bool isHidden = false;
    bool notified = false;
};

class ArticleExportRepository {
public:
    explicit ArticleExportRepository(Database& db);

    // In the order of `ids`; ids that no longer exist are left out.
    std::optional<StorageError> load(const QVector<qint64>& ids, int maxTextLength,
                                     QVector<ExportArticle>* out);

    std::optional<StorageError> markNotified(const QVector<qint64>& ids, qint64 now);

    // Unread articles fetched at or after `since`, newest first, at most `perFeed` of each feed.
    std::optional<StorageError> topUnread(qint64 since, int perFeed, int limit,
                                          QVector<qint64>* ids);

private:
    Database& db_;
};

}  // namespace tide::storage
