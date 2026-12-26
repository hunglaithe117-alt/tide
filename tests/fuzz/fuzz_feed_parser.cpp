#include <cstddef>
#include <cstdint>

#include "core/feed_parser.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    tide::HttpMeta meta;
    meta.finalUrl = QUrl(QStringLiteral("https://example.com/feed.xml"));
    meta.fetchedAt = 1'800'000'000;
    const QByteArray body(reinterpret_cast<const char*>(data), static_cast<qsizetype>(size));
    const tide::ParseResult result = tide::core::FeedParser::parse(body, meta);
    // Promises the ingest pipeline relies on.
    if (result.ok) {
        if (result.feed.items.size() > tide::core::kMaxFeedItems) __builtin_trap();
        for (const tide::ParsedItem& item : result.feed.items) {
            if (item.guid.isEmpty()) __builtin_trap();
        }
    }
    return 0;
}
