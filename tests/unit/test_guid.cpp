// Fallback guids: the order of the sources, and stability across fetches.
#include <catch2/catch_test_macros.hpp>

#include <QCryptographicHash>
#include <QString>
#include <QUrl>

#include "core/guid.h"

using tide::core::articleGuid;

namespace {

QString sha256(const QByteArray& bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QString fromUrl(const char* url) {
    return articleGuid({}, QUrl(QString::fromUtf8(url)), QStringLiteral("t"), {}, false, 0);
}

}  // namespace

TEST_CASE("test_guid_prefers_the_publisher_guid", "[guid]") {
    CHECK(articleGuid(QStringLiteral("  post-1\n"), QUrl(QStringLiteral("https://a.example/")),
                      QStringLiteral("t"), {}, true, 5) == QStringLiteral("post-1"));
}

TEST_CASE("test_guid_hashes_only_guids_over_512_characters", "[guid]") {
    const QString longest(512, QLatin1Char('x'));
    CHECK(articleGuid(longest, {}, {}, {}, false, 0) == longest);
    const QString tooLong(600, QLatin1Char('x'));
    CHECK(articleGuid(tooLong, {}, {}, {}, false, 0) ==
          QStringLiteral("tide-g-") + sha256(QByteArray(600, 'x')));
}

TEST_CASE("test_guid_from_url_uses_the_canonical_url", "[guid]") {
    const QString expected = QStringLiteral("tide-u-") + sha256("https://a.example/post").left(32);
    CHECK(fromUrl("https://a.example/post") == expected);
    CHECK(fromUrl("https://A.example/post/?utm_source=rss&fbclid=1#top") == expected);
    CHECK(fromUrl("https://a.example/post2") != expected);
}

TEST_CASE("test_guid_ignores_urls_that_are_not_http", "[guid]") {
    CHECK(fromUrl("mailto:a@b.example").startsWith(QLatin1String("tide-f-")));
    CHECK(fromUrl("").startsWith(QLatin1String("tide-f-")));
}

TEST_CASE("test_guid_last_resort_hashes_title_author_and_raw_date", "[guid]") {
    const QString title = QStringLiteral("Title");
    const QString author = QStringLiteral("Ann");
    CHECK(articleGuid({}, {}, title, author, true, 1700000000) ==
          QStringLiteral("tide-f-") + sha256("Title\nAnn\n1700000000").left(32));
    // Without a parsed date the value must not matter, whatever a caller leaves in it.
    CHECK(articleGuid({}, {}, title, author, false, 123) ==
          QStringLiteral("tide-f-") + sha256("Title\nAnn\n").left(32));
}
