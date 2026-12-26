// Redaction of URLs before they are logged.
#pragma once

#include <QString>
#include <QUrl>

namespace tide::core {

// Returns `url` in a form that is safe to write to the diagnostic log:
//  - userinfo (`user:pass@`) is removed entirely;
//  - the values of the `token`, `key`, `sig` and `auth` query parameters become literal `***`;
//  - a webhook URL keeps only `scheme://host/***`, because the path of a Slack, Discord or Teams
//    webhook is itself the credential;
//  - the fragment is dropped: OAuth implicit flows carry their bearer token there.
//
// The result is text, not a QUrl: `***` is not percent-encoded.
QString redactUrlForLog(const QUrl& url);

}  // namespace tide::core
