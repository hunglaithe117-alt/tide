// Sources that are ordinary feeds once their address is known: any site, Reddit, Google Alerts and
// calendars. The subscription is a plain Rss feed.
#pragma once

#include "services/sources/http_source.h"
#include "services/sources/source_options.h"

namespace tide::services {

class WebFeedRecipe final : public HttpSourceAdapter {
public:
    explicit WebFeedRecipe(net::HttpFetcher& fetcher) : HttpSourceAdapter(fetcher) {}
    SourceForm form() const override;
    std::optional<SourceValues> valuesFromInput(const QString& input) const override;
    QVector<SourceFieldError> validate(const SourceValues& values) const override;
    // Only accepts a feed's own address. Use FeedFinder to search a page for feeds.
    QFuture<SourceResolveResult> resolve(const SourceValues& values) override;
};

class RedditRecipe final : public HttpSourceAdapter {
public:
    RedditRecipe(net::HttpFetcher& fetcher, const SourceOptions& options)
        : HttpSourceAdapter(fetcher), origin_(options.reddit) {}
    SourceForm form() const override;
    std::optional<SourceValues> valuesFromInput(const QString& input) const override;
    QVector<SourceFieldError> validate(const SourceValues& values) const override;
    QFuture<SourceResolveResult> resolve(const SourceValues& values) override;

    // The .rss address of a subreddit, user or post page; empty for anything else.
    static QUrl feedUrl(const QUrl& page, const QUrl& origin);

private:
    QUrl origin_;
};

class GoogleAlertsRecipe final : public HttpSourceAdapter {
public:
    explicit GoogleAlertsRecipe(net::HttpFetcher& fetcher) : HttpSourceAdapter(fetcher) {}
    SourceForm form() const override;
    std::optional<SourceValues> valuesFromInput(const QString& input) const override;
    QVector<SourceFieldError> validate(const SourceValues& values) const override;
    QFuture<SourceResolveResult> resolve(const SourceValues& values) override;
};

class CalendarRecipe final : public HttpSourceAdapter {
public:
    explicit CalendarRecipe(net::HttpFetcher& fetcher) : HttpSourceAdapter(fetcher) {}
    SourceForm form() const override;
    std::optional<SourceValues> valuesFromInput(const QString& input) const override;
    QVector<SourceFieldError> validate(const SourceValues& values) const override;
    QFuture<SourceResolveResult> resolve(const SourceValues& values) override;

    // Accepts webcal://, a .ics address, and the address of a public Google calendar page.
    static QUrl calendarUrl(const QString& input);
};

}  // namespace tide::services
