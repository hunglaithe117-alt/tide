#include "ui/list/list_catalog.h"

#include <exception>

#include "core/log.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/tag_repository.h"
#include "storage/storage_engine.h"

namespace tide::ui {
namespace {

// Adding several feeds in a row should read the catalogue once.
constexpr int kReloadDelayMs = 80;

struct Lists {
    QVector<Feed> feeds;
    QVector<Folder> folders;
    QVector<Tag> tags;
    bool ok = false;
};

}  // namespace

ListCatalog::ListCatalog(storage::StorageEngine& engine, QObject* parent)
    : QObject(parent), engine_(engine) {
    reload_.setSingleShot(true);
    reload_.setInterval(kReloadDelayMs);
    connect(&reload_, &QTimer::timeout, this, &ListCatalog::load);
    if (storage::StorageSignals* changes = engine_.storageSignals()) {
        connect(changes, &storage::StorageSignals::feedsChanged, &reload_,
                qOverload<>(&QTimer::start));
    }
    load();
}

void ListCatalog::load() {
    engine_
        .submit(storage::StoragePriority::Interactive,
                [](storage::StorageContext& context) {
                    Lists lists;
                    lists.ok = !storage::FeedRepository(context.db).list(&lists.feeds)
                            && !storage::FolderRepository(context.db).list(&lists.folders)
                            && !storage::TagRepository(context.db).list(&lists.tags);
                    return lists;
                })
        .then(this, [this](QFuture<Lists> future) {
            if (future.resultCount() == 0 || !future.result().ok) {
                core::Logger::get("ui")->warn("could not read feed names");
                return;
            }
            const Lists lists = future.result();
            QVector<Named> feeds;
            QVector<Named> folders;
            QVector<Named> tags;
            icons_.clear();
            for (const Feed& feed : lists.feeds) {
                feeds.append({feed.id, feed.displayTitle()});
                QPixmap icon;
                if (!feed.iconBlob.isEmpty() && icon.loadFromData(feed.iconBlob)) {
                    icons_.insert(feed.id, icon);
                }
            }
            for (const Folder& folder : lists.folders) folders.append({folder.id, folder.name});
            for (const Tag& tag : lists.tags) tags.append({tag.id, tag.name});
            names_ = {{core::SearchNameKind::Feed, feeds},
                      {core::SearchNameKind::Folder, folders},
                      {core::SearchNameKind::Tag, tags}};
            tags_ = lists.tags;
            loaded_ = true;
            emit changed();
        });
}

QString ListCatalog::nameOf(core::SearchNameKind kind, qint64 id) const {
    for (const Named& named : names_.value(kind)) {
        if (named.id == id) return named.name;
    }
    return {};
}

QVector<qint64> ListCatalog::find(core::SearchNameKind kind, const QString& name) const {
    const QString wanted = name.trimmed();
    if (wanted.isEmpty()) return {};
    const auto preferred = preferred_.constFind({kind, wanted.toCaseFolded()});
    if (preferred != preferred_.constEnd()) return {*preferred};
    QVector<qint64> exact;
    QVector<qint64> partial;
    for (const Named& named : names_.value(kind)) {
        if (named.name.compare(wanted, Qt::CaseInsensitive) == 0) exact.append(named.id);
        else if (named.name.contains(wanted, Qt::CaseInsensitive)) partial.append(named.id);
    }
    return exact.isEmpty() ? partial : exact;
}

QVector<qint64> ListCatalog::feedIds(const QString& name) const {
    return find(core::SearchNameKind::Feed, name);
}
QVector<qint64> ListCatalog::folderIds(const QString& name) const {
    return find(core::SearchNameKind::Folder, name);
}
QVector<qint64> ListCatalog::tagIds(const QString& name) const {
    return find(core::SearchNameKind::Tag, name);
}

void ListCatalog::prefer(core::SearchNameKind kind, const QString& name, qint64 id) {
    preferred_.insert({kind, name.trimmed().toCaseFolded()}, id);
}

}  // namespace tide::ui
