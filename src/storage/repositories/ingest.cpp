#include "storage/repositories/ingest.h"

#include <QHash>

#include "storage/repositories/statement.h"
#include "storage/repositories/tag_repository.h"
#include "storage/repositories/transaction.h"

namespace tide::storage {
namespace {

StorageError ingestError(const QString& message) {
    return StorageError{StorageErrorCode::Statement, message, QStringLiteral("feed ingest")};
}

std::optional<StorageError> runOnce(Database& db, const char* sql, const QVector<QVariant>& values,
                                    const char* context) {
    Statement statement(db, sql, context);
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bindAll(values)) return failure;
    bool row = false;
    return statement.step(&row);
}

}  // namespace

RuleActionWriter::RuleActionWriter(Database& db) : db_(db) {}

std::optional<StorageError> RuleActionWriter::tagId(const QString& name, qint64* id) {
    const auto known = tagIds_.constFind(name);
    if (known != tagIds_.constEnd()) {
        *id = *known;
        return std::nullopt;
    }
    TagRepository tags(db_);
    tide::Tag tag;
    bool found = false;
    if (auto failure = tags.byName(name, &tag, &found)) return failure;
    if (!found) {
        if (auto failure = tags.insert(name, QString(), &tag.id)) return failure;
        createdTags_ = true;
    }
    tagIds_.insert(name, tag.id);
    *id = tag.id;
    return std::nullopt;
}

std::optional<StorageError> RuleActionWriter::apply(qint64 articleId, const RuleActions& actions,
                                                    qint64 now, bool* applied) {
    if (auto failure = runOnce(
                db_,
                "UPDATE article SET "
                "read_at = CASE WHEN ?2 AND is_read = 0 THEN ?5 ELSE read_at END, "
                "is_read = is_read | ?2, is_starred = is_starred | ?3, is_hidden = is_hidden | ?4 "
                "WHERE id = ?1",
                {articleId, actions.markRead ? 1 : 0, actions.star ? 1 : 0, actions.hide ? 1 : 0,
                 now},
                "rule actions")) {
        return failure;
    }
    *applied = changesOnConnection(db_) == 1;
    if (!*applied) return std::nullopt;
    TagRepository tags(db_);
    for (const QString& name : actions.tags) {
        qint64 id = 0;
        if (auto failure = tagId(name, &id)) return failure;
        if (auto failure = tags.attach(articleId, id)) return failure;
    }
    return std::nullopt;
}

IngestTransaction::IngestTransaction(Database& db) : db_(db) {}

std::optional<StorageError> IngestTransaction::ingest(const IngestRequest& request,
                                                      tide::IngestDelta* delta,
                                                      QVector<InsertedArticle>* inserted) {
    if (request.feedId <= 0) {
        return ingestError(QStringLiteral("ingest needs a feed id"));
    }
    if (request.fetchedAt <= 0) {
        return ingestError(QStringLiteral("ingest needs a fetch timestamp"));
    }
    for (qsizetype index = 0; index < request.items.size(); ++index) {
        // The guid fallback chain always yields a guid; an empty one would collapse every such
        // item into the UNIQUE(feed_id, guid) row, so it is rejected instead of written.
        if (request.items.at(index).guid.isEmpty()) {
            return ingestError(QStringLiteral("ingest item %1 has an empty guid").arg(index));
        }
    }

    // A guid repeated inside one batch is classified exactly once: the last occurrence is the
    // item whose columns the upsert commits, so it is the one that may appear in a delta list.
    // Processing the earlier occurrence too would report the same id as both inserted and
    // updated.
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

    // One indexed lookup for the whole batch.
    QVector<QString> guids;
    guids.reserve(request.items.size());
    for (const IngestArticle& item : request.items) {
        guids.append(item.guid);
    }
    QHash<QString, qint64> known;
    if (auto failure = articles.existingIds(request.feedId, guids, &known)) {
        return failure;
    }

    RuleActionWriter actions(db_);
    tide::IngestDelta collected;
    QVector<InsertedArticle> newArticles;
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
                newArticles.append(InsertedArticle{outcome.id, index});
                if (!item.actions.isEmpty()) {
                    bool applied = false;
                    if (auto failure = actions.apply(outcome.id, item.actions, request.fetchedAt,
                                                     &applied)) {
                        return failure;
                    }
                }
                // After the rules, so a rule can add to a feed's tags but not remove one.
                if (auto failure = runOnce(db_,
                                           "INSERT INTO article_tag (article_id, tag_id) "
                                           "SELECT ?1, tag_id FROM feed_tag WHERE feed_id = ?2 "
                                           "ON CONFLICT DO NOTHING",
                                           {outcome.id, request.feedId}, "feed tags")) {
                    return failure;
                }
                break;
            case UpsertOutcome::Kind::Updated:
                collected.updatedIds.append(outcome.id);
                break;
            case UpsertOutcome::Kind::Unchanged:
                break;
        }
        known.insert(item.guid, outcome.id);

        // The enclosure set is replaced even when the article row was unchanged: a feed can add or
        // drop an attachment without touching any indexed column.
        if (auto failure = articles.replaceEnclosures(outcome.id, item.enclosures)) {
            return failure;
        }
        if (request.onInserted && outcome.kind == UpsertOutcome::Kind::Inserted) {
            if (auto failure = request.onInserted(db_, outcome.id, index)) {
                return failure;
            }
        }
    }

    FeedMetadata metadata = request.metadata;
    metadata.fetchedAt = request.fetchedAt;
    if (auto failure = feeds.recordFetch(request.feedId, metadata)) {
        return failure;
    }

    if (request.sourceConfigJson) {
        if (auto failure = runOnce(db_, "UPDATE feed SET source_config_json = ?2 WHERE id = ?1",
                                   {request.feedId, *request.sourceConfigJson},
                                   "feed source config")) {
            return failure;
        }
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
    if (inserted != nullptr) *inserted = newArticles;
    createdTags_ = actions.createdTags();
    return std::nullopt;
}

}  // namespace tide::storage
