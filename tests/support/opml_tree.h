// The subscription graph as comparable lines, independent of row ids.
#pragma once

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

#include "core/types.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "support/storage_fixture.h"

namespace tide::test {

struct Subscriptions {
    QStringList folders;               // "Parent/Child", in sidebar order.
    QHash<QString, Feed> feeds;        // By url_key.
    QHash<QString, QString> folderOf;  // url_key -> folder path, "" at the top level.
};

inline Subscriptions subscriptions(StorageFixture& fixture) {
    return fixture.run([](storage::StorageContext& context) {
        QVector<Folder> folders;
        QVector<Feed> feeds;
        StorageFixture::check(storage::FolderRepository(context.db).list(&folders));
        StorageFixture::check(storage::FeedRepository(context.db).list(&feeds));
        QHash<qint64, Folder> byId;
        for (const Folder& folder : folders) byId.insert(folder.id, folder);
        const auto pathOf = [&](std::optional<qint64> id) {
            QStringList names;
            while (id) {
                names.prepend(byId.value(*id).name);
                id = byId.value(*id).parentId;
            }
            return names.join(QLatin1Char('/'));
        };
        Subscriptions result;
        for (const Folder& folder : folders) result.folders << pathOf(folder.id);
        for (const Feed& feed : feeds) {
            result.feeds.insert(feed.urlKey, feed);
            result.folderOf.insert(feed.urlKey, pathOf(feed.folderId));
        }
        return result;
    });
}

}  // namespace tide::test
