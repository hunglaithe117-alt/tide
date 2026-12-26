// Moves subscriptions in and out of the database as OPML.
//
// Reading, parsing and writing files happens on the global thread pool. Only the database part
// runs on the storage thread, as one Background command.
#pragma once

#include <QByteArray>
#include <QFuture>
#include <QString>
#include <QVector>
#include <QtGlobal>

#include "services/opml_document.h"

namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

struct OpmlDuplicate {
    QString title;
    QString url;
};

struct ImportReport {
    int importedCount = 0;
    int skippedDuplicateCount = 0;
    int createdFolderCount = 0;
    // Existing subscriptions without a folder that were put into the one the file names.
    int assignedFolderCount = 0;
    QVector<OpmlDuplicate> skippedDuplicates;  // One entry per skippedDuplicateCount.
    QVector<OpmlFailure> failedItems;          // Can be passed to retryFailed().
    QString error;  // Set when nothing was imported because the file or the database failed.

    bool ok() const noexcept { return error.isEmpty(); }
};

struct ExportReport {
    int feedCount = 0;
    int folderCount = 0;
    QString error;  // Set when the file was not written; a previous file is then untouched.

    bool ok() const noexcept { return error.isEmpty(); }
};

class OpmlService {
public:
    // `engine` must be started and must outlive the service.
    explicit OpmlService(tide::storage::StorageEngine& engine);
    // Waits for file reads and parses in progress, because they still hand work to the engine.
    ~OpmlService();

    OpmlService(const OpmlService&) = delete;
    OpmlService& operator=(const OpmlService&) = delete;

    // Adds the feeds and folders of a document. Existing folders are reused, never renamed or
    // removed. All changes are one transaction: a report with an error means no change at all,
    // while invalid items are listed in failedItems and do not stop the rest.
    //
    // `nowEpoch` is the time the first batch of new feeds becomes due; 0 means the clock.
    // Every future here is canceled if the engine closes first, so check isCanceled() before
    // result().
    QFuture<ImportReport> import(const QByteArray& bytes, qint64 nowEpoch = 0);
    QFuture<ImportReport> importFile(const QString& path, qint64 nowEpoch = 0);

    // Imports failed items again, with whatever corrections the user made to their URLs, into the
    // folders they came from.
    QFuture<ImportReport> retryFailed(const QVector<OpmlFailure>& items, qint64 nowEpoch = 0);

    // Writes every subscription to `path`, replacing the file only once it is complete.
    QFuture<ExportReport> exportFile(const QString& path, qint64 nowEpoch = 0);

private:
    template <typename Parse>
    QFuture<ImportReport> startImport(qint64 nowEpoch, Parse parse);

    tide::storage::StorageEngine& engine_;
    QVector<QFuture<QFuture<ImportReport>>> parsing_;
};

}  // namespace tide::services
