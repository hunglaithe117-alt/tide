#include "net/net_anchor.h"

#include <QNetworkAccessManager>

namespace tide::net {

QString layerName() {
    // Touching the Qt Network type proves Qt6::Network is on this target's link interface, and
    // that no other layer is where QNetworkAccessManager gets included.
    return QStringLiteral("tide_net");
}

}  // namespace tide::net
