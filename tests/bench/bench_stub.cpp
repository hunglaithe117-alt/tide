// Placeholder so tide_bench exists with its final link interface (01 §2). T5.7 adds the
// 500-feed / 200k-article benchmarks; those numbers are evidence only from conan-release.
#include <catch2/catch_test_macros.hpp>

#include <QString>

#include "ui/ui_anchor.h"

TEST_CASE("tide_bench links the UI layer") {
    REQUIRE(tide::ui::layerName() == QStringLiteral("tide_ui"));
}
