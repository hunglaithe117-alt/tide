// Proves the layer link interfaces from the consumer side (01 §2): this TU sees only what
// tide_services propagates, and resolves symbols from core, net and services through it.
#include <catch2/catch_test_macros.hpp>

#include <QString>

#include "core/url.h"
#include "net/net_anchor.h"
#include "services/services_anchor.h"

TEST_CASE("tide_services resolves the layers below it") {
    // 02 §2.1 — canonicalUrlKey is a real tide_core translation unit, so resolving it here
    // proves the core edge through tide_services' link interface; net and services are still
    // each represented by their anchor because neither has a second TU yet.
    CHECK(tide::core::canonicalUrlKey(
              QStringLiteral("HTTPS://Example.COM:443/feed/?utm_source=x#top"))
          == QStringLiteral("https://example.com/feed"));
    REQUIRE(tide::net::layerName() == QStringLiteral("tide_net"));
    REQUIRE(tide::services::layerName() == QStringLiteral("tide_services"));
}
