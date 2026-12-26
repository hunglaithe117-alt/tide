// The seam between fetching a feed and storing it.
#pragma once

#include <QFuture>
#include <QString>

#include <functional>
#include <optional>

#include "core/types.h"
#include "net/fetch_types.h"

namespace tide::services {

struct IngestJob {
    Feed feed;  // As it was when the request was sent.
    net::FetchResult response;
    qint64 startedAt = 0;
    qint64 finishedAt = 0;
    // The feed's next due time, given the <ttl> the body carried. Safe on any thread.
    std::function<qint64(std::optional<int> ttlMinutes)> nextFetchAt;
};

struct IngestOutcome {
    bool ok = false;
    QString error;  // Shown to the user in feed diagnostics when !ok.
};

class IFeedIngestor {
public:
    virtual ~IFeedIngestor() = default;

    // Parses and stores a 200 response. On success the implementation has committed the articles,
    // the feed's counters and one fetch_log row. On failure it has written nothing: the scheduler
    // records the failed attempt.
    virtual QFuture<IngestOutcome> ingest(IngestJob job) = 0;
};

}  // namespace tide::services
