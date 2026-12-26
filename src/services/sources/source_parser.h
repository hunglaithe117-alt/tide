// Turns the body of a fetched source into a ParsedFeed, whatever kind of source it is.
//
// For the ingest pipeline: call parseSource() instead of core::FeedParser::parse(), then
//  - outcome Ok: sanitize and store `feed.items` as usual. `feed.ttlMinutes` already includes the
//    shortest interval the source tolerates, so pass it to IngestJob::nextFetchAt and store it.
//  - `updatedConfigJson` set: write it to feed.source_config_json in the same transaction as the
//    articles. It holds a mailbox cursor; saving it apart from them would lose or repeat mail.
//  - any other outcome: store nothing and return IngestOutcome{false, error}. `error` is fit to
//    show to the user. The feed stays enabled.
#pragma once

#include <QString>
#include <QtGlobal>

#include <optional>

#include "core/types.h"
#include "net/fetch_types.h"

namespace tide::services {

enum class SourceOutcome {
    Ok,             // Zero items is fine: the source is simply empty.
    FormatChanged,  // The page loaded, but its layout is not the expected one any more.
    Unusable        // Not a feed, damaged settings, or a private or missing account.
};

struct ParsedSource {
    SourceOutcome outcome = SourceOutcome::Unusable;
    QString error;   // Set unless Ok. Never quotes the body or a URL.
    QString format;  // "rss2", "atom1", "ics", "telegram", ... for diagnostics.
    ParsedFeed feed;
    std::optional<QString> updatedConfigJson;

    bool ok() const { return outcome == SourceOutcome::Ok; }
};

// Pure and safe to call on any thread. Uses feed.sourceKind, feed.sourceConfigJson, feed.url and
// feed.lastSuccessAt. Items keep unsanitized HTML; every guid is final.
ParsedSource parseSource(const Feed& feed, const net::FetchResult& response, qint64 fetchedAt);

// The shortest polite interval between two visits, in minutes; 0 when there is none.
int minPollMinutes(SourceKind kind);

}  // namespace tide::services
