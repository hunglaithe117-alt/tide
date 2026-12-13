// Log safety: the one function allowed to turn a URL into log text (01 §6).
#pragma once

#include <QString>
#include <QUrl>

namespace tide::core {

// Returns `url` in a form that is safe to write to the diagnostic log.
//
// Three rules from 01 §6:
//  - userinfo (`user:pass@`) is removed entirely;
//  - the values of the `token`, `key`, `sig` and `auth` query parameters become literal `***`;
//  - a webhook URL keeps only `scheme://host/***`, because the path of a Slack, Discord or
//    Teams webhook is itself the credential.
//
// The fragment is dropped rather than masked: it is never sent over HTTP, and implicit OAuth
// flows carry their bearer token there.
//
// The result is text, not a QUrl: `***` is not percent-encoded and the caller writes the
// string straight into a log record.
QString redactUrlForLog(const QUrl& url);

}  // namespace tide::core
