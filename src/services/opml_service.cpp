#include "core/ready_future.h"
#include "services/opml_service.h"

#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QPair>
#include <QSaveFile>
#include <QtConcurrent>

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include "core/log.h"
#include "core/schedule_math.h"
#include "core/types.h"
#include "core/url.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/transaction.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

using tide::storage::FeedRepository;
using tide::storage::FolderRepository;
using tide::storage::StorageContext;
using tide::storage::StorageEngine;
using tide::storage::StorageError;
using tide::storage::StoragePriority;
using tide::storage::Transaction;

qint64 resolveNow(qint64 nowEpoch) {
    return nowEpoch > 0 ? nowEpoch : QDateTime::currentSecsSinceEpoch();
}

// SQLite's NOCASE folds ASCII only. Folding more would merge folders the schema keeps apart.
QString foldLikeNocase(const QString& name) {
    QString folded = name;
    for (QChar& character : folded) {
        if (character >= QLatin1Char('A') && character <= QLatin1Char('Z')) {
            character = QChar(static_cast<char16_t>(character.unicode() + ('a' - 'A')));
        }
    }
    return folded;
}

// Row ids start at 1, so 0 can stand for "top level".
qint64 parentKey(const std::optional<qint64>& id) {
    return id.value_or(0);
}

class Importer {
public:
    Importer(StorageContext& context, qint64 now)
        : folders_(context.db), feeds_(context.db), now_(now) {}

    std::optional<StorageError> run(const OpmlDocument& document) {
        if (auto failure = loadExisting()) return failure;
        // Parents come first in the document, so every parent id is known when it is needed.
        std::vector<qint64> folderIds;
        folderIds.reserve(static_cast<std::size_t>(document.folders.size()));
        for (const OpmlFolder& folder : document.folders) {
            qint64 id = 0;
            const std::optional<qint64> parent = idAt(folderIds, folder.parent);
            if (auto failure = findOrCreateFolder(folder.name, parent, &id)) return failure;
            folderIds.push_back(id);
        }
        for (const OpmlFeed& feed : document.feeds) {
            if (auto failure = addFeed(feed, idAt(folderIds, feed.folder))) return failure;
        }
        return std::nullopt;
    }

    ImportReport takeReport() { return std::move(report_); }

private:
    static std::optional<qint64> idAt(const std::vector<qint64>& ids, int index) {
        return index < 0 ? std::nullopt
                         : std::optional<qint64>(ids.at(static_cast<std::size_t>(index)));
    }

    std::optional<StorageError> loadExisting() {
        QVector<Folder> folders;
        if (auto failure = folders_.list(&folders)) return failure;
        for (const Folder& folder : folders) {
            const qint64 parent = parentKey(folder.parentId);
            folderIds_.insert({parent, foldLikeNocase(folder.name)}, folder.id);
            int& next = nextFolderPosition_[parent];
            next = std::max(next, folder.position + 1);
        }
        QVector<Feed> feeds;
        if (auto failure = feeds_.list(&feeds)) return failure;
        for (const Feed& feed : feeds) {
            int& next = nextFeedPosition_[parentKey(feed.folderId)];
            next = std::max(next, feed.position + 1);
            feedsByKey_.insert(feed.urlKey, feed);
        }
        return std::nullopt;
    }

    std::optional<StorageError> findOrCreateFolder(const QString& name,
                                                   const std::optional<qint64>& parent,
                                                   qint64* id) {
        const QPair<qint64, QString> key{parentKey(parent), foldLikeNocase(name)};
        const auto existing = folderIds_.constFind(key);
        if (existing != folderIds_.constEnd()) {
            *id = *existing;
            return std::nullopt;
        }
        Folder folder;
        folder.parentId = parent;
        folder.name = name;
        folder.position = nextFolderPosition_[parentKey(parent)]++;
        folder.createdAt = now_;
        if (auto failure = folders_.insert(folder, id)) return failure;
        folderIds_.insert(key, *id);
        ++report_.createdFolderCount;
        return std::nullopt;
    }

    std::optional<StorageError> addFeed(const OpmlFeed& source,
                                        const std::optional<qint64>& folderId) {
        const QString urlKey = core::canonicalUrlKey(source.url);
        const auto existing = feedsByKey_.find(urlKey);
        if (existing != feedsByKey_.end()) {
            ++report_.skippedDuplicateCount;
            report_.skippedDuplicates.append(OpmlDuplicate{source.title, source.url});
            // A feed the user already filed stays where it is.
            if (!folderId || existing->folderId) return std::nullopt;
            existing->folderId = folderId;
            existing->position = nextFeedPosition_[*folderId]++;
            existing->updatedAt = now_;
            ++report_.assignedFolderCount;
            return feeds_.update(*existing);
        }

        Feed feed;
        feed.url = source.url;
        feed.urlKey = urlKey;
        feed.title = source.title;
        feed.customTitle = source.customTitle;
        feed.siteUrl = source.siteUrl;
        feed.folderId = folderId;
        feed.position = nextFeedPosition_[parentKey(folderId)]++;
        feed.nextFetchAt = core::staggerNextFetch(report_.importedCount, now_);
        feed.createdAt = now_;
        feed.updatedAt = now_;
        if (auto failure = feeds_.insert(feed, &feed.id)) return failure;
        feedsByKey_.insert(urlKey, feed);
        ++report_.importedCount;
        return std::nullopt;
    }

    FolderRepository folders_;
    FeedRepository feeds_;
    qint64 now_;
    ImportReport report_;
    QHash<QPair<qint64, QString>, qint64> folderIds_;
    QHash<QString, Feed> feedsByKey_;
    QHash<qint64, int> nextFolderPosition_;
    QHash<qint64, int> nextFeedPosition_;
};

ImportReport importError(const StorageError& error) {
    core::Logger::get("db")->warn("OPML import rolled back: {}", error.message.toStdString());
    ImportReport report;
    report.error = QStringLiteral("The subscriptions could not be saved: %1").arg(error.message);
    return report;
}

ImportReport applyImport(StorageContext& context, const OpmlParseResult& parsed, qint64 now) {
    Transaction transaction(context.db, "opml import");
    if (auto failure = transaction.failure()) return importError(*failure);
    Importer importer(context, now);
    if (auto failure = importer.run(parsed.document)) return importError(*failure);
    if (auto failure = transaction.commit()) return importError(*failure);

    ImportReport report = importer.takeReport();
    report.failedItems = parsed.failures;
    if (report.importedCount + report.createdFolderCount + report.assignedFolderCount > 0) {
        context.deltas.feedsChanged();
    }
    core::Logger::get("app")->info("OPML import: {} imported, {} duplicates, {} failed",
                                   report.importedCount, report.skippedDuplicateCount,
                                   report.failedItems.size());
    return report;
}

struct Snapshot {
    OpmlDocument document;
    QString error;
};

Snapshot readSubscriptions(StorageContext& context) {
    Snapshot snapshot;
    QVector<Folder> folders;
    QVector<Feed> feeds;
    auto failure = FolderRepository(context.db).list(&folders);
    if (!failure) failure = FeedRepository(context.db).list(&feeds);
    if (failure) {
        snapshot.error =
            QStringLiteral("The subscriptions could not be read: %1").arg(failure->message);
        return snapshot;
    }

    // list() orders siblings by position but not parents before children: a folder can be moved
    // under one with a higher id.
    QHash<qint64, QVector<Folder>> children;
    for (const Folder& folder : std::as_const(folders)) {
        children[parentKey(folder.parentId)].append(folder);
    }
    QHash<qint64, int> indexOf;
    const auto appendTree = [&](const Folder& top, int parentIndex) {
        std::vector<QPair<Folder, int>> pending{{top, parentIndex}};
        while (!pending.empty()) {
            const auto [folder, parent] = pending.back();
            pending.pop_back();
            if (indexOf.contains(folder.id)) continue;
            const int index = static_cast<int>(snapshot.document.folders.size());
            indexOf.insert(folder.id, index);
            snapshot.document.folders.append(OpmlFolder{parent, folder.name});
            const QVector<Folder> below = children.value(folder.id);
            for (auto child = below.crbegin(); child != below.crend(); ++child) {
                pending.push_back({*child, index});
            }
        }
    };
    for (const Folder& folder : children.value(0)) appendTree(folder, -1);
    // Folders in a parent cycle are unreachable from the top; losing their feeds would be worse
    // than exporting them in the wrong place.
    for (const Folder& folder : std::as_const(folders)) {
        if (!indexOf.contains(folder.id)) appendTree(folder, -1);
    }

    for (const Feed& feed : std::as_const(feeds)) {
        OpmlFeed out;
        out.folder = feed.folderId ? indexOf.value(*feed.folderId, -1) : -1;
        out.title = feed.title;
        out.customTitle = feed.customTitle;
        out.url = feed.url;
        out.siteUrl = feed.siteUrl;
        snapshot.document.feeds.append(out);
    }
    return snapshot;
}

ExportReport writeSnapshot(const Snapshot& snapshot, const QString& path) {
    ExportReport report;
    report.error = snapshot.error;
    if (!report.ok()) return report;

    const QByteArray bytes = serializeOpml(snapshot.document);
    // Writes beside the target and renames, so a crash never leaves half a file under this name.
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        report.error = QStringLiteral("The file could not be written: %1").arg(file.errorString());
        return report;
    }
    report.feedCount = static_cast<int>(snapshot.document.feeds.size());
    report.folderCount = static_cast<int>(snapshot.document.folders.size());
    return report;
}

OpmlParseResult parseFile(const QString& path) {
    OpmlParseResult result;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        result.error = QStringLiteral("The file could not be read: %1").arg(file.errorString());
        return result;
    }
    // One byte past the limit is enough for the parser to refuse the file.
    const QByteArray bytes = file.read(kMaxOpmlBytes + 1);
    if (file.error() != QFileDevice::NoError) {
        result.error = QStringLiteral("The file could not be read: %1").arg(file.errorString());
        return result;
    }
    return parseOpml(bytes);
}

}  // namespace

OpmlService::OpmlService(StorageEngine& engine) : engine_(engine) {}

OpmlService::~OpmlService() {
    for (QFuture<QFuture<ImportReport>>& future : parsing_) future.waitForFinished();
}

template <typename Parse>
QFuture<ImportReport> OpmlService::startImport(qint64 nowEpoch, Parse parse) {
    parsing_.removeIf(
        [](const QFuture<QFuture<ImportReport>>& future) { return future.isFinished(); });
    const qint64 now = resolveNow(nowEpoch);
    QFuture<QFuture<ImportReport>> parsing = QtConcurrent::run([engine = &engine_, now,
                                                                parse = std::move(parse)] {
        const OpmlParseResult parsed = parse();
        if (!parsed.ok()) {
            ImportReport report;
            report.error = parsed.error;
            return core::makeReadyFuture(report);
        }
        return engine->submit(StoragePriority::Background, [parsed, now](StorageContext& context) {
            return applyImport(context, parsed, now);
        });
    });
    parsing_.append(parsing);
    return parsing.unwrap();
}

QFuture<ImportReport> OpmlService::import(const QByteArray& bytes, qint64 nowEpoch) {
    return startImport(nowEpoch, [bytes] { return parseOpml(bytes); });
}

QFuture<ImportReport> OpmlService::importFile(const QString& path, qint64 nowEpoch) {
    return startImport(nowEpoch, [path] { return parseFile(path); });
}

QFuture<ImportReport> OpmlService::retryFailed(const QVector<OpmlFailure>& items, qint64 nowEpoch) {
    return startImport(nowEpoch, [items] { return opmlFromFailures(items); });
}

QFuture<ExportReport> OpmlService::exportFile(const QString& path, qint64 nowEpoch) {
    const qint64 now = resolveNow(nowEpoch);
    return engine_
        .submit(StoragePriority::Background,
                [](StorageContext& context) { return readSubscriptions(context); })
        .then(QtFuture::Launch::Async, [path, now](Snapshot snapshot) {
            snapshot.document.title = QStringLiteral("Tide Subscriptions");
            snapshot.document.createdAt = now;
            return writeSnapshot(snapshot, path);
        });
}

}  // namespace tide::services
