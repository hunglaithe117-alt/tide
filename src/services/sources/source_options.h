// Where the sources live, so that tests can point them at a local server.
#pragma once

#include <functional>

#include <QUrl>

#include "net/imap_session.h"

namespace tide::services {

struct SourceOptions {
    QUrl youTube{QStringLiteral("https://www.youtube.com")};
    QUrl googleNews{QStringLiteral("https://news.google.com")};
    QUrl bluesky{QStringLiteral("https://public.api.bsky.app")};
    QUrl telegram{QStringLiteral("https://t.me")};
    QUrl reddit{QStringLiteral("https://www.reddit.com")};
    // Tests only: replaces https://<instance>.
    QUrl mastodonOriginForTests;
    net::ImapSessionOptions imap;
    // Reads `network.allow_local_feeds` at the time of each mail visit.
    std::function<bool()> allowLocalNetwork;
};

}  // namespace tide::services
