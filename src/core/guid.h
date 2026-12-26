// The identity of an article inside its feed.
#pragma once

#include <QString>
#include <QUrl>
#include <QtGlobal>

namespace tide::core {

// Longest publisher guid stored verbatim; longer ones are hashed.
inline constexpr int kMaxGuidLength = 512;

// Returns the guid to store, never empty. In order: the publisher's guid, a hash of the canonical
// http(s) URL, a hash of title, author and date.
//
// Never pass the fetch time or a date derived from it. A guid that changes between fetches inserts
// the same article again on every refresh. `rawPublishedAt` is therefore the parsed date before
// clamping, and it is ignored unless `hasParsedDate` is true.
QString articleGuid(const QString& publisherGuid, const QUrl& url, const QString& title,
                    const QString& author, bool hasParsedDate, qint64 rawPublishedAt);

}  // namespace tide::core
