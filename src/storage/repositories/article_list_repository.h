// What the article list needs besides plain pages: duplicate grouping, preview images and bulk
// state changes that report which rows really changed.
#pragma once

#include <QHash>
#include <QString>
#include <QVector>

#include <optional>

#include "core/types.h"
#include "storage/database.h"
#include "storage/repositories/query_builder.h"

namespace tide::storage {

// Which articles tell the same story. `primaryOf` maps every grouped article to the one shown;
// `count` maps a primary to how many others it stands for. Ungrouped articles are in neither.
struct DuplicateGroups {
    QHash<qint64, qint64> primaryOf;
    QHash<qint64, int> count;
};

// The part of an article that decides grouping.
struct DuplicateKey {
    qint64 id = 0;
    qint64 feedId = 0;
    QString hash;
    qint64 publishedAt = 0;
};

// Articles with one hash form a group while each is at most `windowSeconds` (inclusive) younger
// than the oldest one, which is the primary (lowest feed id, then id, on a tie). Two articles of
// one feed never share a group: a feed that republishes a post means both.
DuplicateGroups groupDuplicates(QVector<DuplicateKey> articles, qint64 windowSeconds);

class ArticleListRepository {
public:
    explicit ArticleListRepository(Database& db);

    // Every article of the view that shares a hash with one of `hashes`.
    std::optional<StorageError> sameHash(const tide::Scope& scope, const PageFilter& filter,
                                         const QStringList& hashes,
                                         QVector<tide::ArticleListItem>* out);

    // The first image of each article: its body, else an image enclosure. Articles without one are
    // absent.
    std::optional<StorageError> previewImages(const QVector<qint64>& ids,
                                              QHash<qint64, QString>* out);

    // `changed` receives the ids whose state differed. For read -> unread, `readAt` receives when
    // each of them had been read, in the same order.
    std::optional<StorageError> setRead(const QVector<qint64>& ids, bool read, qint64 now,
                                        QVector<qint64>* changed, QVector<qint64>* readAt);
    // Marks read again with the original times.
    std::optional<StorageError> restoreRead(const QVector<qint64>& ids,
                                            const QVector<qint64>& readAt);
    std::optional<StorageError> setHidden(const QVector<qint64>& ids, bool hidden,
                                          QVector<qint64>* changed);

    // The other members of the articles' duplicate groups, over the whole library.
    std::optional<StorageError> duplicatesOf(const QVector<qint64>& ids, qint64 windowSeconds,
                                             QVector<qint64>* out);

private:
    Database& db_;
};

// The address of the first real picture in sanitized HTML, skipping one-pixel trackers.
QString firstImageUrl(const QString& html);

}  // namespace tide::storage
