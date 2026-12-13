#include "storage/repositories/ingest.h"

#include <QHash>

#include "storage/repositories/statement.h"
#include "storage/repositories/transaction.h"

namespace tide::storage {
namespace {

StorageError ingestError(const QString& message) {
    return StorageError{StorageErrorCode::Statement, message, QStringLiteral("feed ingest")};
}

}  // namespace

IngestTransaction::IngestTransaction(Database& db) : db_(db) {}

std::optional<StorageError> IngestTransaction::ingest(const IngestRequest& request,
                                                      tide::IngestDelta* delta) {
    if (request.feedId <= 0) {
        return ingestError(QStringLiteral("ingest needs a feed id"));
    }
    if (request.fetchedAt <= 0) {
        return ingestError(QStringLiteral("ingest needs a fetch timestamp"));
    }
    for (qsizetype index = 0; index < request.items.size(); ++index) {
        // 04 §1.4's fallback chain always yields a guid; an empty one would collapse every such
        // item into the UNIQUE(feed_id, guid) row, so it is rejected instead of written.
        if (request.items.at(index).guid.isEmpty()) {
            return ingestError(QStringLiteral("ingest item %1 has an empty guid").arg(index));
        }
    }

    // A guid repeated inside one batch is classified exactly once: the last occurrence is the
    // item whose columns the upsert commits, so it is the one that may appear in a delta list.
    // Processing the earlier occurrence too would report the same id as both inserted and
    // updated (02 §5.4 step 2).
    QHash<QString, qsizetype> lastOccurrence;
    lastOccurrence.reserve(request.items.size());
    for (qsizetype index = 0; index < request.items.size(); ++index) {
        lastOccurrence.insert(request.items.at(index).guid, index);
    }

    Transaction transaction(db_, "feed ingest");
    if (auto failure = transaction.failure()) {
        return failure;
    }

    ArticleRepository articles(db_);
    FeedRepository feeds(db_);
    FetchLogRepository fetchLogs(db_);

    // 02 §5.4 step 1 — one indexed lookup for the whole batch.
    QVector<QString> guids;
    guids.reserve(request.items.size());
    for (const IngestArticle& item : request.items) {
        guids.append(item.guid);
    }
    QHash<QString, qint64> known;
    if (auto failure = articles.existingIds(request.feedId, guids, &known)) {
        return failure;
    }

    tide::IngestDelta collected;
    for (qsizetype index = 0; index < request.items.size(); ++index) {
        const IngestArticle& item = request.items.at(index);
        if (lastOccurrence.value(item.guid) != index) {
            continue;  // An earlier duplicate; the last occurrence is the one that is committed.
        }
        UpsertOutcome outcome;
        if (auto failure = articles.upsert(request.feedId, item, request.fetchedAt,
                                           known.value(item.guid, 0), &outcome)) {
            return failure;
        }
        switch (outcome.kind) {
            case UpsertOutcome::Kind::Inserted:
                collected.insertedIds.append(outcome.id);
                break;
            case UpsertOutcome::Kind::Updated:
                collected.updatedIds.append(outcome.id);
                break;
            case UpsertOutcome::Kind::Unchanged:
                break;
        }
        known.insert(item.guid, outcome.id);

        // D-009.1 — the enclosure set is replaced even when the article row was unchanged: a
        // feed can add or drop an attachment without touching any indexed column.
        if (auto failure = articles.replaceEnclosures(outcome.id, item.enclosures)) {
            return failure;
        }
    }

    FeedMetadata metadata = request.metadata;
    metadata.fetchedAt = request.fetchedAt;
    if (auto failure = feeds.recordFetch(request.feedId, metadata)) {
        return failure;
    }

    FetchLogEntry entry = request.fetchLog;
    entry.feedId = request.feedId;
    if (entry.startedAt == 0) {
        entry.startedAt = request.fetchedAt;
    }
    if (entry.finishedAt == 0) {
        entry.finishedAt = request.fetchedAt;
    }
    entry.itemCount = static_cast<int>(request.items.size());
    qint64 logId = 0;
    if (auto failure = fetchLogs.insert(entry, &logId)) {
        return failure;
    }

    if (auto failure = transaction.commit()) {
        return failure;
    }
    *delta = collected;
    return std::nullopt;
}

}  // namespace tide::storage
