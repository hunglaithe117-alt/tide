// One feed fetch, one transaction.
//
// Inside the transaction: pre-query the batch's (guid, id) pairs, upsert and classify, apply rule
// actions and then the feed's tags to new rows, replace each article's enclosure set, update the feed counters, insert one fetch_log row. Either all
// of it commits or none of it does, so a reader can never see a feed whose last_fetch_at moved
// while its articles did not.
#pragma once

#include <QHash>
#include <QString>
#include <QVector>

#include <functional>
#include <optional>

#include "core/types.h"
#include "storage/database.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/fetch_log_repository.h"

namespace tide::storage {

struct IngestRequest {
    qint64 feedId = 0;

    // Epoch seconds of this fetch. Also article.fetched_at: the retention guard measures its
    // 30-day unread protection from it, so a 0 is rejected rather than written.
    qint64 fetchedAt = 0;

    QVector<IngestArticle> items;

    // Channel metadata. custom_title is never part of it.
    FeedMetadata metadata;

    // Progress a source adapter keeps between fetches. Unset leaves the stored value alone.
    std::optional<QString> sourceConfigJson;

    // More work for a new article, `item` being its index in `items`. Runs inside the transaction
    // once the row, its tags and its enclosures exist; an error rolls everything back.
    std::function<std::optional<StorageError>(Database&, qint64 articleId, qsizetype item)>
            onInserted;

    // One diagnostics row. `feedId` and the timestamps are filled from the request when the
    // caller leaves them at 0.
    FetchLogEntry fetchLog;
};

// A new row and the request item it came from.
struct InsertedArticle {
    qint64 id = 0;
    qsizetype item = 0;
};

// Applies rule actions to stored articles, inside the caller's transaction. One instance per
// transaction: it remembers the tags it has looked up.
class RuleActionWriter {
public:
    explicit RuleActionWriter(Database& db);

    // `applied` is false when the article does not exist.
    std::optional<StorageError> apply(qint64 articleId, const RuleActions& actions, qint64 now,
                                      bool* applied);

    bool createdTags() const { return createdTags_; }

private:
    std::optional<StorageError> tagId(const QString& name, qint64* id);

    Database& db_;
    QHash<QString, qint64> tagIds_;
    bool createdTags_ = false;
};

class IngestTransaction {
public:
    explicit IngestTransaction(Database& db);

    // Returns the ids that were inserted and updated, in batch order. There is no removed list:
    // ingest never deletes an article (retention owns deletion). `inserted`, when given, names
    // the item behind each inserted id, in the same order.
    std::optional<StorageError> ingest(const IngestRequest& request, tide::IngestDelta* delta,
                                       QVector<InsertedArticle>* inserted = nullptr);

    // Whether the last ingest() created a tag.
    bool createdTags() const { return createdTags_; }

private:
    Database& db_;
    bool createdTags_ = false;
};

}  // namespace tide::storage
