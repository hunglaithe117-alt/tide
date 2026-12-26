// This file sees only what tide_services propagates, and resolves symbols from core, net and
// services through it.
#include <catch2/catch_test_macros.hpp>

#include <QString>

#include <optional>

#include "core/url.h"
#include "net/http_fetcher.h"
#include "services/navigation_router.h"

TEST_CASE("tide_services resolves the layers below it", "[link_graph]") {
    // canonicalUrlKey is defined in a tide_core source file, so resolving it proves core is linked
    // through tide_services.
    CHECK(tide::core::canonicalUrlKey(
              QStringLiteral("HTTPS://Example.COM:443/feed/?utm_source=x#top"))
          == QStringLiteral("https://example.com/feed"));
    CHECK(QString::fromLatin1(tide::net::fetchStatusName(tide::net::FetchStatus::Ok))
          == QStringLiteral("ok"));
    // The deep-link parser proves tide_services itself is linked.
    const std::optional<tide::services::NavigationRequest> request =
            tide::services::parseNavigationArgument(QStringLiteral("tide://article/42"));
    REQUIRE(request.has_value());
    CHECK(request->kind == tide::services::NavigationKind::Article);
    CHECK(request->articleId == 42);
}
