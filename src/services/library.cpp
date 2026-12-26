#include "core/ready_future.h"
#include "services/library.h"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QRegularExpression>

#include <memory>
#include <stdexcept>
#include <utility>

#include "core/log.h"
#include "core/url.h"
#include "services/fetch_scheduler.h"
#include "services/sources/source_registry.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/statement.h"
#include "storage/repositories/tag_repository.h"
#include "storage/repositories/transaction.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

using storage::StorageContext;
using storage::StorageError;
using storage::StoragePriority;
using Failure = std::optional<StorageError>;

// A context of its own, spelled so that lupdate finds the strings.
struct Text {
    Q_DECLARE_TR_FUNCTIONS(Library)
};

LibraryResult failed(const StorageError& error) {
    core::Logger::get("db")->error("library: {}", error.message.toStdString());
    return {Text::tr("The change could not be saved. %1").arg(error.message), 0, false};
}

struct NothingElse {
    void operator()(StorageContext&) const {}
};

// Runs `body(context, result)` in one transaction. A result with an error rolls it back.
// `committed(context)` reports what else changed, once it has.
template <typename Body, typename Committed = NothingElse>
QFuture<LibraryResult> change(storage::StorageEngine& engine, Body body,
                              Committed committed = {}) {
    return engine.submit(StoragePriority::Interactive, [body = std::move(body),
                                                        committed = std::move(committed)](
                                                               StorageContext& context) {
        LibraryResult result;
        storage::Transaction transaction(context.db, "library change");
        if (auto failure = transaction.failure()) return failed(*failure);
        if (Failure failure = body(context, result)) return failed(*failure);
        if (!result.ok()) return result;
        if (auto failure = transaction.commit()) return failed(*failure);
        committed(context);
        context.deltas.feedsChanged();
        return result;
    });
}

QFuture<LibraryResult> refused(const QString& error) {
    return core::makeReadyFuture(LibraryResult{error, 0, false});
}

QString placeError(storage::PlaceResult result) {
    switch (result) {
        case storage::PlaceResult::Placed: return {};
        case storage::PlaceResult::NotFound: return Text::tr("That item no longer exists.");
        case storage::PlaceResult::IntoItself:
            return Text::tr("A folder cannot be moved into itself or one of its subfolders.");
        case storage::PlaceResult::TooDeep:
            return Text::tr("Folders can be nested %1 levels deep at most.").arg(core::kMaxFolderDepth);
    }
    return {};
}

Failure folderNamed(StorageContext& context, const QString& name, std::optional<qint64> parentId,
                    qint64* id) {
    QVector<Folder> folders;
    if (auto failure = storage::FolderRepository(context.db).list(&folders)) return failure;
    *id = 0;
    for (const Folder& folder : folders) {
        if (folder.parentId == parentId
            && folder.name.compare(name, Qt::CaseInsensitive) == 0) {
            *id = folder.id;
        }
    }
    return std::nullopt;
}

}  // namespace

Library::Library(storage::StorageEngine& engine, FetchScheduler* scheduler)
    : engine_(engine), scheduler_(scheduler) {}

QString Library::cleanName(const QString& name) {
    return name.normalized(QString::NormalizationForm_KC).simplified();
}

bool Library::isColor(const QString& color) {
    static const QRegularExpression pattern(QStringLiteral("\\A#[0-9a-fA-F]{6}\\z"));
    return color.isEmpty() || pattern.match(color).hasMatch();
}

qint64 Library::todayStart() {
    return QDate::currentDate().startOfDay().toSecsSinceEpoch();
}

QFuture<LibrarySnapshot> Library::snapshot() {
    return engine_.submit(
            StoragePriority::Interactive, [today = todayStart()](StorageContext& context) {
                LibrarySnapshot out;
                Failure failure = storage::FeedRepository(context.db).list(&out.feeds);
                if (!failure) failure = storage::FolderRepository(context.db).list(&out.folders);
                if (!failure) failure = storage::TagRepository(context.db).list(&out.tags);
                if (!failure) {
                    failure = storage::SavedSearchRepository(context.db).list(&out.savedSearches);
                }
                if (!failure) {
                    failure = storage::LibraryRepository(context.db).counts(today, &out.counts);
                }
                if (failure) out.error = failure->message;
                return out;
            });
}

QFuture<storage::LibraryCounts> Library::counts() {
    return engine_.submit(
            StoragePriority::Interactive, [today = todayStart()](StorageContext& context) {
                storage::LibraryCounts counts;
                if (auto failure = storage::LibraryRepository(context.db).counts(today, &counts)) {
                    // Thrown so that nobody mistakes a failure for "nothing unread".
                    throw std::runtime_error(failure->message.toStdString());
                }
                return counts;
            });
}

QFuture<LibraryResult> Library::addFeed(Feed feed) {
    if (feed.urlKey.isEmpty()) feed.urlKey = core::canonicalUrlKey(feed.url);
    if (feed.urlKey.isEmpty()) return refused(Text::tr("This is not a valid feed address."));
    if (feed.title.isEmpty()) feed.title = feed.url;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    feed.createdAt = now;
    feed.updatedAt = now;
    feed.nextFetchAt = now;
    QFuture<LibraryResult> added =
            change(engine_, [feed](StorageContext& context, LibraryResult& result) -> Failure {
                storage::FeedRepository feeds(context.db);
                Feed existing;
                if (auto failure = feeds.byUrlKey(feed.urlKey, &existing, &result.existed)) {
                    return failure;
                }
                if (result.existed) {
                    result.id = existing.id;
                    return std::nullopt;
                }
                if (auto failure = feeds.insert(feed, &result.id)) return failure;
                storage::PlaceResult placed{};
                return storage::LibraryRepository(context.db)
                        .placeFeed(result.id, feed.folderId, -1, &placed);
            });
    if (scheduler_ == nullptr) return added;
    return added.then(scheduler_, [scheduler = scheduler_](const LibraryResult& result) {
        if (result.ok() && !result.existed) scheduler->refresh({result.id});
        return result;
    });
}

QFuture<LibraryResult> Library::removeFeed(qint64 feedId) {
    if (scheduler_ != nullptr) scheduler_->cancelFeed(feedId);
    // Read before the row goes: the kind says which secrets the feed had.
    auto kind = std::make_shared<SourceKind>(SourceKind::Rss);
    // The posts go with the feed by cascade, which the lists showing them must hear about.
    auto posts = std::make_shared<QVector<qint64>>();
    QFuture<LibraryResult> removed = change(
            engine_,
            [feedId, kind, posts](StorageContext& context, LibraryResult&) -> Failure {
                storage::FeedRepository feeds(context.db);
                Feed feed;
                bool found = false;
                if (auto failure = feeds.get(feedId, &feed, &found)) return failure;
                if (found) *kind = feed.sourceKind;
                storage::Statement owned(context.db, "SELECT id FROM article WHERE feed_id = ?1",
                                         "feed posts");
                if (auto failure = owned.bind(1, feedId)) return failure;
                for (bool row = false;;) {
                    if (auto failure = owned.step(&row)) return failure;
                    if (!row) break;
                    posts->append(owned.integer64(0));
                }
                return feeds.remove(feedId);
            },
            [posts](StorageContext& context) { context.deltas.removed(*posts); });
    if (sources_ == nullptr) return removed;
    return removed.then([sources = sources_, feedId, kind](const LibraryResult& result) {
        // Only after the commit, so that a failed removal keeps a working feed. Feed ids are
        // reused, so a secret left behind could reach another subscription.
        QString error;
        if (result.ok() && !sources->removeSecret(*kind, feedId, &error)) {
            core::Logger::get("app")->warn("feed secret not removed: {}", error.toStdString());
        }
        return result;
    });
}

QFuture<LibraryResult> Library::enableFeed(qint64 feedId) {
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    QFuture<LibraryResult> enabled =
            change(engine_, [feedId, now](StorageContext& context, LibraryResult&) {
                return storage::FeedRepository(context.db).resetForManualRefresh(feedId, now);
            });
    if (scheduler_ == nullptr) return enabled;
    return enabled.then(scheduler_,
                        [scheduler = scheduler_, feedId](const LibraryResult& result) {
                            if (result.ok()) scheduler->refresh({feedId});
                            return result;
                        });
}

QFuture<LibraryResult> Library::renameFeed(qint64 feedId, const QString& name) {
    return change(engine_, [feedId, name = name.simplified()](StorageContext& context,
                                                              LibraryResult&) {
        return storage::LibraryRepository(context.db).renameFeed(feedId, name);
    });
}

QFuture<LibraryResult> Library::moveFeed(qint64 feedId, std::optional<qint64> folderId,
                                         int index) {
    return change(engine_, [=](StorageContext& context, LibraryResult& result) -> Failure {
        storage::PlaceResult placed{};
        if (auto failure = storage::LibraryRepository(context.db)
                                   .placeFeed(feedId, folderId, index, &placed)) {
            return failure;
        }
        result.error = placeError(placed);
        return std::nullopt;
    });
}

QFuture<LibraryResult> Library::setFeedTags(qint64 feedId, const QVector<qint64>& tagIds) {
    return change(engine_, [feedId, tagIds](StorageContext& context, LibraryResult&) {
        return storage::LibraryRepository(context.db).setFeedTags(feedId, tagIds);
    });
}

QFuture<QVector<Tag>> Library::feedTags(qint64 feedId) {
    return engine_.submit(StoragePriority::Interactive, [feedId](StorageContext& context) {
        QVector<Tag> tags;
        if (auto failure = storage::LibraryRepository(context.db).feedTags(feedId, &tags)) {
            throw std::runtime_error(failure->message.toStdString());
        }
        return tags;
    });
}

QFuture<LibraryResult> Library::addFolder(const QString& name, std::optional<qint64> parentId) {
    const QString clean = name.simplified();
    if (clean.isEmpty()) return refused(Text::tr("Enter a name for the folder."));
    return change(engine_, [clean, parentId](StorageContext& context,
                                             LibraryResult& result) -> Failure {
        qint64 existing = 0;
        if (auto failure = folderNamed(context, clean, parentId, &existing)) return failure;
        if (existing != 0) {
            result.error = Text::tr("There is already a folder named \"%1\" here.").arg(clean);
            return std::nullopt;
        }
        // Inserted at the top level and then placed, so the depth limit has one implementation.
        // The interim name cannot collide: control characters never survive simplified().
        storage::FolderRepository folders(context.db);
        Folder folder;
        folder.name = QString(QChar(1));
        folder.createdAt = QDateTime::currentSecsSinceEpoch();
        if (auto failure = folders.insert(folder, &result.id)) return failure;
        storage::PlaceResult placed{};
        if (auto failure = storage::LibraryRepository(context.db)
                                   .placeFolder(result.id, parentId, -1, &placed)) {
            return failure;
        }
        result.error = placeError(placed);
        return result.ok() ? folders.rename(result.id, clean) : std::nullopt;
    });
}

QFuture<LibraryResult> Library::renameFolder(qint64 folderId, const QString& name) {
    const QString clean = name.simplified();
    if (clean.isEmpty()) return refused(Text::tr("Enter a name for the folder."));
    return change(engine_, [folderId, clean](StorageContext& context,
                                             LibraryResult& result) -> Failure {
        storage::FolderRepository folders(context.db);
        QVector<Folder> all;
        if (auto failure = folders.list(&all)) return failure;
        for (const Folder& folder : all) {
            if (folder.id != folderId) continue;
            qint64 existing = 0;
            if (auto failure = folderNamed(context, clean, folder.parentId, &existing)) {
                return failure;
            }
            if (existing != 0 && existing != folderId) {
                result.error = Text::tr("There is already a folder named \"%1\" here.").arg(clean);
                return std::nullopt;
            }
            return folders.rename(folderId, clean);
        }
        result.error = placeError(storage::PlaceResult::NotFound);
        return std::nullopt;
    });
}

QFuture<LibraryResult> Library::moveFolder(qint64 folderId, std::optional<qint64> parentId,
                                           int index) {
    return change(engine_, [=](StorageContext& context, LibraryResult& result) -> Failure {
        QVector<Folder> all;
        if (auto failure = storage::FolderRepository(context.db).list(&all)) return failure;
        for (const Folder& folder : all) {
            if (folder.id != folderId) continue;
            qint64 existing = 0;
            if (auto failure = folderNamed(context, folder.name, parentId, &existing)) {
                return failure;
            }
            if (existing != 0 && existing != folderId) {
                result.error =
                        Text::tr("There is already a folder named \"%1\" here.").arg(folder.name);
                return std::nullopt;
            }
        }
        storage::PlaceResult placed{};
        if (auto failure = storage::LibraryRepository(context.db)
                                   .placeFolder(folderId, parentId, index, &placed)) {
            return failure;
        }
        result.error = placeError(placed);
        return std::nullopt;
    });
}

QFuture<LibraryResult> Library::removeFolder(qint64 folderId) {
    return change(engine_, [folderId](StorageContext& context, LibraryResult&) {
        return storage::FolderRepository(context.db).remove(folderId);
    });
}

QFuture<storage::FolderImpact> Library::folderImpact(qint64 folderId) {
    return engine_.submit(StoragePriority::Interactive, [folderId](StorageContext& context) {
        storage::FolderImpact impact;
        if (auto failure =
                    storage::LibraryRepository(context.db).folderImpact(folderId, &impact)) {
            throw std::runtime_error(failure->message.toStdString());
        }
        return impact;
    });
}

QFuture<LibraryResult> Library::addTag(const QString& name, const QString& color) {
    const QString clean = cleanName(name);
    if (clean.isEmpty()) return refused(Text::tr("Enter a name for the tag."));
    if (!isColor(color)) return refused(Text::tr("Choose a colour such as #2a7a3b."));
    return change(engine_, [clean, color](StorageContext& context,
                                          LibraryResult& result) -> Failure {
        storage::TagRepository tags(context.db);
        Tag existing;
        if (auto failure = tags.byName(clean, &existing, &result.existed)) return failure;
        if (result.existed) {
            result.id = existing.id;
            return std::nullopt;
        }
        return tags.insert(clean, color, &result.id);
    });
}

QFuture<LibraryResult> Library::updateTag(qint64 tagId, const QString& name,
                                          const QString& color) {
    const QString clean = cleanName(name);
    if (clean.isEmpty()) return refused(Text::tr("Enter a name for the tag."));
    if (!isColor(color)) return refused(Text::tr("Choose a colour such as #2a7a3b."));
    return change(engine_, [=](StorageContext& context, LibraryResult& result) -> Failure {
        storage::TagRepository tags(context.db);
        Tag existing;
        bool found = false;
        if (auto failure = tags.byName(clean, &existing, &found)) return failure;
        if (found && existing.id != tagId) {
            result.error = Text::tr("There is already a tag named \"%1\".").arg(existing.name);
            return std::nullopt;
        }
        if (auto failure = tags.rename(tagId, clean)) return failure;
        // An open article shows its tags' names.
        QVector<qint64> posts;
        if (auto failure = tags.articleIds(tagId, &posts)) return failure;
        context.deltas.updated(posts);
        return tags.setColor(tagId, color);
    });
}

QFuture<LibraryResult> Library::removeTag(qint64 tagId) {
    return change(engine_, [tagId](StorageContext& context, LibraryResult&) -> Failure {
        storage::TagRepository tags(context.db);
        // The rows of these posts stop showing that they are tagged.
        QVector<qint64> posts;
        if (auto failure = tags.articleIds(tagId, &posts)) return failure;
        context.deltas.updated(posts);
        return tags.remove(tagId);
    });
}

QFuture<int> Library::tagPostCount(qint64 tagId) {
    return engine_.submit(StoragePriority::Interactive, [tagId](StorageContext& context) {
        QVector<qint64> posts;
        if (auto failure = storage::TagRepository(context.db).articleIds(tagId, &posts)) {
            throw std::runtime_error(failure->message.toStdString());
        }
        return static_cast<int>(posts.size());
    });
}

QFuture<LibraryResult> Library::removeSavedSearch(qint64 id) {
    return change(engine_, [id](StorageContext& context, LibraryResult&) {
        return storage::SavedSearchRepository(context.db).remove(id);
    });
}

}  // namespace tide::services
