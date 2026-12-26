// Checks the server addresses a user types for AI and sync.
#pragma once

#include <QString>
#include <QUrl>

namespace tide::services {

// This machine, or an address that only exists on the local network.
bool isLocalEndpoint(const QUrl& url);

struct EndpointCheck {
    QUrl url;       // Without a trailing slash, query or fragment. Invalid when `error` is set.
    QString error;  // Fit to show to the user.
};

// Plain http is accepted only for local endpoints: these requests carry credentials.
EndpointCheck checkEndpoint(const QString& text);

}  // namespace tide::services
