// Specialized source adapters: YouTube, Google News, Mastodon, Bluesky, Telegram, HTML Scrape,
// and IMAP newsletter mailboxes.
#pragma once

#include <QDeadlineTimer>
#include <QHash>
#include <QMutex>
#include <QString>
#include <QUrl>

#include "services/sources/http_source.h"
#include "services/sources/source_options.h"

namespace tide::platform {
class IKeychainBridge;
}

namespace tide::services {

class YouTubeAdapter final : public HttpSourceAdapter {
public:
    YouTubeAdapter(net::HttpFetcher& fetcher, const SourceOptions& options)
        : HttpSourceAdapter(fetcher), origin_(options.youTube) {}

    SourceForm form() const override;
    std::optional<SourceValues> valuesFromInput(const QString& input) const override;
    QVector<SourceFieldError> validate(const SourceValues& values) const override;
    QFuture<SourceResolveResult> resolve(const SourceValues& values) override;

    static QString extractChannelId(const QByteArray& html);

private:
    // A handle's channel id does not change, so its page is read at most once a day. The answer
    // arrives on the fetcher's thread, hence the lock.
    struct CachedChannel {
        QString id;
        QDeadlineTimer expires;
    };
    QString cachedChannelId(const QString& page) const;
    void cacheChannelId(const QString& page, const QString& channelId);

    QUrl origin_;
    mutable QMutex cacheMutex_;
    QHash<QString, CachedChannel> channelIds_;
};

class GoogleNewsAdapter final : public HttpSourceAdapter {
public:
    GoogleNewsAdapter(net::HttpFetcher& fetcher, const SourceOptions& options)
        : HttpSourceAdapter(fetcher), origin_(options.googleNews) {}

    SourceForm form() const override;
    std::optional<SourceValues> valuesFromInput(const QString& input) const override;
    QVector<SourceFieldError> validate(const SourceValues& values) const override;
    QFuture<SourceResolveResult> resolve(const SourceValues& values) override;

private:
    QUrl origin_;
};

class MastodonAdapter final : public HttpSourceAdapter {
public:
    MastodonAdapter(net::HttpFetcher& fetcher, const SourceOptions& options)
        : HttpSourceAdapter(fetcher), originOverride_(options.mastodonOriginForTests) {}

    SourceForm form() const override;
    std::optional<SourceValues> valuesFromInput(const QString& input) const override;
    QVector<SourceFieldError> validate(const SourceValues& values) const override;
    QFuture<SourceResolveResult> resolve(const SourceValues& values) override;

    struct Account {
        QString user;
        QString instance;
        QString tag;  // Set for a hashtag page, where `user` is empty.
    };
    static std::optional<Account> parseAccount(const QString& input);

private:
    QUrl originOverride_;
};

class BlueskyAdapter final : public HttpSourceAdapter {
public:
    BlueskyAdapter(net::HttpFetcher& fetcher, const SourceOptions& options)
        : HttpSourceAdapter(fetcher), apiOrigin_(options.bluesky) {}

    SourceForm form() const override;
    std::optional<SourceValues> valuesFromInput(const QString& input) const override;
    QVector<SourceFieldError> validate(const SourceValues& values) const override;
    QFuture<SourceResolveResult> resolve(const SourceValues& values) override;

    static QString parseActor(const QString& input);

private:
    QUrl apiOrigin_;
};

class TelegramAdapter final : public HttpSourceAdapter {
public:
    TelegramAdapter(net::HttpFetcher& fetcher, const SourceOptions& options)
        : HttpSourceAdapter(fetcher), origin_(options.telegram) {}

    SourceForm form() const override;
    std::optional<SourceValues> valuesFromInput(const QString& input) const override;
    QVector<SourceFieldError> validate(const SourceValues& values) const override;
    QFuture<SourceResolveResult> resolve(const SourceValues& values) override;

    static QString parseChannel(const QString& input);

private:
    QUrl origin_;
};

class HtmlScrapeAdapter final : public HttpSourceAdapter {
public:
    explicit HtmlScrapeAdapter(net::HttpFetcher& fetcher) : HttpSourceAdapter(fetcher) {}

    SourceForm form() const override;
    std::optional<SourceValues> valuesFromInput(const QString& input) const override;
    QVector<SourceFieldError> validate(const SourceValues& values) const override;
    QFuture<SourceResolveResult> resolve(const SourceValues& values) override;
};

class ImapAdapter final : public ISourceAdapter {
public:
    ImapAdapter(platform::IKeychainBridge* keychain, const SourceOptions& options)
        : keychain_(keychain),
          imapOptions_(options.imap),
          allowLocalNetwork_(options.allowLocalNetwork) {}

    SourceForm form() const override;
    std::optional<SourceValues> valuesFromInput(const QString& input) const override;
    QVector<SourceFieldError> validate(const SourceValues& values) const override;
    QFuture<SourceResolveResult> resolve(const SourceValues& values) override;
    QFuture<net::FetchResult> fetch(const Feed& feed, net::FetchRequest request) override;

    static QString secretKeyForFeed(qint64 feedId);
    static QByteArray encodeBatch(const net::ImapFetchResult& fetched);

private:
    QFuture<net::ImapFetchResult> runSession(net::ImapRequest request) const;

    platform::IKeychainBridge* keychain_ = nullptr;
    net::ImapSessionOptions imapOptions_;
    std::function<bool()> allowLocalNetwork_;
};

}  // namespace tide::services
