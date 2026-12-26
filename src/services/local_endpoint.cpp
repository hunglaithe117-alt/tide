#include "services/local_endpoint.h"

#include <QCoreApplication>
#include <QHostAddress>

namespace tide::services {
namespace {

// A context of its own, spelled so that lupdate finds the strings.
struct Text {
    Q_DECLARE_TR_FUNCTIONS(ServerAddress)
};

}  // namespace

bool isLocalEndpoint(const QUrl& url) {
    QString host = url.host().toLower();
    while (host.endsWith(QLatin1Char('.'))) host.chop(1);
    if (host == QLatin1String("localhost") || host.endsWith(QLatin1String(".localhost"))
        || host.endsWith(QLatin1String(".local"))) {
        return true;
    }
    QHostAddress address;
    if (!address.setAddress(host)) return false;
    if (address.isLoopback()) return true;
    // Link-local is left out on purpose: that range holds cloud metadata services.
    for (const char* range : {"10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16", "fc00::/7"}) {
        const auto subnet = QHostAddress::parseSubnet(QString::fromLatin1(range));
        if (address.protocol() == subnet.first.protocol() && address.isInSubnet(subnet)) return true;
    }
    return false;
}

EndpointCheck checkEndpoint(const QString& text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) return {{}, Text::tr("Enter the server address.")};
    QUrl url(trimmed, QUrl::StrictMode);
    const QString scheme = url.scheme();
    const bool isHttp = scheme == QLatin1String("http");
    if (!url.isValid() || url.host().isEmpty() || (!isHttp && scheme != QLatin1String("https"))) {
        return {{}, Text::tr("Enter a full address that starts with https://.")};
    }
    if (!url.userInfo().isEmpty()) {
        return {{}, Text::tr("Remove the user name and password from the address.")};
    }
    if (isHttp && !isLocalEndpoint(url)) {
        return {{}, Text::tr("Use https:// for a server outside this network.")};
    }
    url.setQuery(QString());
    url.setFragment(QString());
    QString path = url.path(QUrl::FullyEncoded);
    while (path.endsWith(QLatin1Char('/'))) path.chop(1);
    url.setPath(path, QUrl::TolerantMode);
    return {url, {}};
}

}  // namespace tide::services
