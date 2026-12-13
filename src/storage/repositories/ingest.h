// One feed fetch, one transaction (02 §5.4).
//
// The order inside the transaction is the order the spec gives: pre-query the batch's
// (guid, id) pairs, upsert and classify, replace each article's enclosure set, update the feed
// counters, insert one fetch_log row. Either all of it commits or none of it does, so a reader
// can never see a feed whose last_fetch_at moved while its articles did not.
#pragma once

#include <QString>
#include <QVector>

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

    // 02 §5.4 step 4 — channel metadata. custom_title is never part of it.
    FeedMetadata metadata;

    // 02 §5.4 step 5 — one diagnostics row. `feedId` and the timestamps are filled from the
    // request when the caller leaves them at 0.
    FetchLogEntry fetchLog;
};

class IngestTransaction {
public:
    explicit IngestTransaction(Database& db);

    // Returns the ids that were inserted and updated, in batch order. There is no removed list:
    // ingest never deletes an article (retention owns deletion, T1.6).
    std::optional<StorageError> ingest(const IngestRequest& request, tide::IngestDelta* delta);

private:
    Database& db_;
};

}  // namespace tide::storage
