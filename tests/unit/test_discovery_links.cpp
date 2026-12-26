#include <catch2/catch_test_macros.hpp>

#include <QElapsedTimer>
#include <QString>
#include <QUrl>

#include "core/discovery_links.h"

using tide::core::DiscoveryLinkExtractor;
using tide::core::extractDiscoveryLinks;

namespace {

const QUrl kPage(QStringLiteral("https://example.com/blog/index.html"));

std::string joined(const QVector<QUrl>& urls) {
    QStringList list;
    for (const QUrl& url : urls) list.append(url.toString(QUrl::FullyEncoded));
    return list.join(u' ').toStdString();
}

std::string feeds(const char* html) {
    const DiscoveryLinkExtractor extractor;
    const tide::IDiscoveryLinkExtractor& interface = extractor;
    return joined(interface.feedLinks(QString::fromUtf8(html), kPage));
}

std::string icons(const char* html) {
    const DiscoveryLinkExtractor extractor;
    const tide::IDiscoveryLinkExtractor& interface = extractor;
    return joined(interface.iconLinks(QString::fromUtf8(html), kPage));
}

}  // namespace

TEST_CASE("test_discovery_links_accepts_feed_types_in_document_order", "[discovery_links]") {
    CHECK(feeds("<html><head>"
                "<link rel=alternate type='application/rss+xml' href='rss.xml'>"
                "<LINK REL='Alternate' TYPE='Application/Atom+XML; charset=utf-8' HREF='/atom'>"
                "<link rel='alternate home' type=' application/feed+json ' href='//cdn.test/f'>"
                "<link rel=alternate type='application/rss+xml' href='rss.xml'>"
                "</head></html>") ==
          "https://example.com/blog/rss.xml https://example.com/atom https://cdn.test/f");
}

TEST_CASE("test_discovery_links_rejects_other_types_and_relations", "[discovery_links]") {
    CHECK(feeds("<link rel=alternate type='text/html' href='/feed'>"
                "<link rel=alternate hreflang=vi href='/vi/feed'>"
                "<link rel=stylesheet type='application/rss+xml' href='/feed'>"
                "<link rel=alternate type='application/json+oembed' href='/oembed?url=feed'>"
                "<link rel=alternate type='application/rss+xml'>"
                "<a rel=alternate type='application/rss+xml' href='/feed'>x</a>") == "");
}

TEST_CASE("test_discovery_links_plain_json_needs_a_feed_like_url", "[discovery_links]") {
    CHECK(feeds("<link rel=alternate type='application/json' href='/wp-json/wp/v2/posts/1'>"
                "<link rel=alternate type='application/json' href='/feed.json'>"
                "<link rel=alternate type='application/json' href='/x?format=RSS'>") ==
          "https://example.com/feed.json https://example.com/x?format=RSS");
}

TEST_CASE("test_discovery_links_icons", "[discovery_links]") {
    const char* const html =
        "<link rel='icon' href='/i.png'><link rel='shortcut icon' href='/s.ico'>"
        "<link rel='apple-touch-icon' href='/t.png'><link rel='mask-icon' href='/m.svg'>"
        "<link rel='icon' href='data:image/png;base64,AA'>"
        "<link rel='icon' href='javascript:alert(1)'>";
    CHECK(icons(html) ==
          "https://example.com/i.png https://example.com/s.ico https://example.com/t.png");
    CHECK(feeds(html) == "");
}

TEST_CASE("test_discovery_links_honours_base_href_for_both_lists", "[discovery_links]") {
    // <base> also applies to links that come before it, and only the first one counts.
    const char* const html =
        "<link rel=icon href='i.png'><base target=_blank>"
        "<base href='/root/'><base href='https://other.test/'>"
        "<link rel=alternate type='application/rss+xml' href='feed'>";
    CHECK(icons(html) == "https://example.com/root/i.png");
    CHECK(feeds(html) == "https://example.com/root/feed");
    CHECK(extractDiscoveryLinks(QString::fromUtf8(html), kPage).baseUrl ==
          QUrl(QStringLiteral("https://example.com/root/")));
}

TEST_CASE("test_discovery_links_ignores_an_unsafe_base", "[discovery_links]") {
    for (const char* base : {"javascript:x", "file:///etc/", "data:text/html,x", ""}) {
        const std::string html =
            std::string("<base href='") + base + "'><link rel=icon href='i.png'>";
        CHECK(icons(html.c_str()) == "https://example.com/blog/i.png");
    }
}

TEST_CASE("test_discovery_links_finds_links_outside_head_but_not_in_scripts", "[discovery_links]") {
    CHECK(
        feeds("<body><p>x<link rel=alternate type='application/rss+xml' href='/late'>"
              "<script>'<link rel=alternate type=application/rss+xml href=/js>'</script>"
              "<!-- <link rel=alternate type=application/rss+xml href=/comment> -->"
              "<template><link rel=alternate type='application/rss+xml' href='/tpl'></template>") ==
        "https://example.com/late");
}

TEST_CASE("test_discovery_links_is_bounded_on_hostile_pages", "[discovery_links]") {
    CHECK(feeds("") == "");
    QString html = QStringLiteral("<div>").repeated(100000);
    for (int i = 0; i < 20000; ++i) {
        html += QStringLiteral("<link rel=alternate type='application/rss+xml' href='/%1'>").arg(i);
    }
    QElapsedTimer timer;
    timer.start();
    CHECK(extractDiscoveryLinks(html, kPage).feeds.size() == 64);
    CHECK(timer.elapsed() < 5000);
}
