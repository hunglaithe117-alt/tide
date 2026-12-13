// Proves the layer link interfaces from the consumer side (01 §2): this TU sees only what
// tide_services propagates, and resolves symbols from core, net and services through it.
#include <catch2/catch_test_macros.hpp>

#include <QString>

#include <optional>

#include "core/url.h"
#include "net/net_anchor.h"
#include "services/navigation_router.h"

TEST_CASE("tide_services resolves the layers below it") {
    // 02 §2.1 — canonicalUrlKey is a real tide_core translation unit, so resolving it here
    // proves the core edge through tide_services' link interface; net is still represented by
    // its anchor because it has no second TU yet.
    CHECK(tide::core::canonicalUrlKey(
              QStringLiteral("HTTPS://Example.COM:443/feed/?utm_source=x#top"))
          == QStringLiteral("https://example.com/feed"));
    REQUIRE(tide::net::layerName() == QStringLiteral("tide_net"));
    // tide_services has real translation units now, so the services edge is proven by one of
    // them: the deep-link parser the single-instance hand-off runs every launch argument
    // through (01 §7).
    const std::optional<tide::services::NavigationRequest> request =
            tide::services::parseNavigationArgument(QStringLiteral("tide://article/42"));
    REQUIRE(request.has_value());
    CHECK(request->kind == tide::services::NavigationKind::Article);
    CHECK(request->articleId == 42);
}
