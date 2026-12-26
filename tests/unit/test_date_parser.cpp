// Feed dates. Expected epochs were computed with `date -u`, not with the parser.
#include <catch2/catch_test_macros.hpp>

#include <QString>

#include <optional>

#include "core/date_parser.h"

using tide::core::parseFeedDate;

namespace {

constexpr qint64 kJan2 = 1704164645;  // 2024-01-02T03:04:05Z

std::optional<qint64> parse(const char* text) {
    return parseFeedDate(QString::fromUtf8(text));
}

}  // namespace

TEST_CASE("test_date_parser_reads_iso_8601", "[date_parser]") {
    CHECK(parse("2024-01-02T03:04:05Z") == kJan2);
    CHECK(parse("2024-01-02t03:04:05z") == kJan2);
    CHECK(parse("2024-01-02T03:04:05.999Z") == kJan2);
    CHECK(parse("2024-01-02T03:04:05.123456789+00:00") == kJan2);
    CHECK(parse("2024-01-02T10:04:05+07:00") == kJan2);
    CHECK(parse("2024-01-02T10:04:05+0700") == kJan2);
    CHECK(parse("2024-01-02T10:04:05+07") == kJan2);
    CHECK(parse("2024-01-01T21:34:05-05:30") == kJan2);
    CHECK(parse("2024-01-02T03:04Z") == kJan2 - 5);
}

TEST_CASE("test_date_parser_reads_dates_without_a_zone_as_utc", "[date_parser]") {
    CHECK(parse("2024-01-02 03:04:05") == kJan2);
    CHECK(parse("2024-01-02T03:04:05") == kJan2);
    CHECK(parse("2024-01-02") == 1704153600);
    CHECK(parse("  2024-01-02\n") == 1704153600);
}

TEST_CASE("test_date_parser_reads_rfc_822", "[date_parser]") {
    CHECK(parse("Tue, 02 Jan 2024 03:04:05 GMT") == kJan2);
    CHECK(parse("Tue, 2 Jan 2024 03:04:05 +0000") == kJan2);
    CHECK(parse("02 Jan 24 03:04:05 UTC") == kJan2);
    CHECK(parse("Tuesday, 02 January 2024 03:04:05 UT") == kJan2);
    CHECK(parse("Tue, 02 Jan 2024 10:04:05 +0700 (ICT)") == kJan2);
    CHECK(parse("Tue, 02 Jan 2024 03:04 GMT") == kJan2 - 5);
    // The weekday is wrong; the date still counts.
    CHECK(parse("Fri, 02 Jan 2024 03:04:05 GMT") == kJan2);
    CHECK(parse("01 Jan 99 00:00:00 GMT") == 915148800);
}

TEST_CASE("test_date_parser_knows_north_american_zones", "[date_parser]") {
    CHECK(parse("Tue, 02 Jan 2024 03:04:05 EST") == kJan2 + 5 * 3600);
    CHECK(parse("Tue, 02 Jan 2024 03:04:05 EDT") == kJan2 + 4 * 3600);
    CHECK(parse("Tue, 02 Jan 2024 03:04:05 CST") == kJan2 + 6 * 3600);
    CHECK(parse("Tue, 02 Jan 2024 03:04:05 CDT") == kJan2 + 5 * 3600);
    CHECK(parse("Tue, 02 Jan 2024 03:04:05 MST") == kJan2 + 7 * 3600);
    CHECK(parse("Tue, 02 Jan 2024 03:04:05 PST") == kJan2 + 8 * 3600);
    CHECK(parse("Tue, 02 Jan 2024 03:04:05 pdt") == kJan2 + 7 * 3600);
}

TEST_CASE("test_date_parser_rejects_what_it_cannot_place", "[date_parser]") {
    CHECK_FALSE(parse("").has_value());
    CHECK_FALSE(parse("yesterday").has_value());
    CHECK_FALSE(parse("Tue, 02 Jan 2024 03:04:05 XYZ").has_value());
    CHECK_FALSE(parse("2024-02-30T00:00:00Z").has_value());
    CHECK_FALSE(parse("2024-01-02T25:00:00Z").has_value());
    CHECK_FALSE(parse("2024-01-02T03:61:00Z").has_value());
    CHECK_FALSE(parse("2024-01-02T03:04:05Zjunk").has_value());
    CHECK_FALSE(parse("2024-01-02T03:04:05+99:00").has_value());
    CHECK_FALSE(parse("32 Jan 2024 00:00:00 GMT").has_value());
    CHECK_FALSE(parse("02 Foo 2024 00:00:00 GMT").has_value());
    CHECK_FALSE(parseFeedDate(QString(100000, QLatin1Char('9'))).has_value());
}

TEST_CASE("test_date_parser_handles_leap_days_and_leap_seconds", "[date_parser]") {
    CHECK(parse("2024-02-29T00:00:00Z") == 1709164800);
    CHECK_FALSE(parse("2023-02-29T00:00:00Z").has_value());
    CHECK(parse("2016-12-31T23:59:60Z") == 1483228799);
}
