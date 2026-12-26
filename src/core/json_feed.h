// JSON Feed 1.x. Called through FeedParser::parse, which has already checked the size.
#pragma once

#include <QByteArray>

#include "core/types.h"

namespace tide::core {

ParseResult parseJsonFeed(const QByteArray& body, const HttpMeta& meta);

}  // namespace tide::core
