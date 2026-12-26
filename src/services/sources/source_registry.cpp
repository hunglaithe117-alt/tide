#include "services/sources/source_registry.h"

#include "net/http_fetcher.h"
#include "platform/interfaces/keychain_bridge.h"
#include "services/sources/source_adapters.h"
#include "services/sources/url_recipes.h"

namespace tide::services {

SourceRegistry::SourceRegistry(net::HttpFetcher& fetcher, platform::IKeychainBridge* keychain,
                               SourceOptions options)
    : fetcher_(fetcher), keychain_(keychain) {
    // Order defines the Discover cards and input-detection priority (specific recipes before plain
    // web feed).
    add(std::make_unique<YouTubeAdapter>(fetcher_, options), SourceKind::YouTube);
    add(std::make_unique<MastodonAdapter>(fetcher_, options), SourceKind::Mastodon);
    add(std::make_unique<BlueskyAdapter>(fetcher_, options), SourceKind::Bluesky);
    add(std::make_unique<TelegramAdapter>(fetcher_, options), SourceKind::Telegram);
    add(std::make_unique<RedditRecipe>(fetcher_, options));
    add(std::make_unique<GoogleNewsAdapter>(fetcher_, options), SourceKind::GoogleNews);
    add(std::make_unique<GoogleAlertsRecipe>(fetcher_));
    add(std::make_unique<CalendarRecipe>(fetcher_));
    add(std::make_unique<HtmlScrapeAdapter>(fetcher_), SourceKind::HtmlScrape);
    add(std::make_unique<ImapAdapter>(keychain_, options), SourceKind::Imap);
    add(std::make_unique<WebFeedRecipe>(fetcher_), SourceKind::Rss);
}

SourceRegistry::~SourceRegistry() = default;

void SourceRegistry::add(std::unique_ptr<ISourceAdapter> adapter, std::optional<SourceKind> kind) {
    ISourceAdapter* raw = adapter.get();
    const QString id = raw->form().id;
    byId_.insert(id, raw);
    if (kind) byKind_.insert(static_cast<int>(*kind), raw);
    adapters_.push_back(std::move(adapter));
}

QVector<SourceForm> SourceRegistry::forms() const {
    QVector<SourceForm> out;
    out.reserve(static_cast<qsizetype>(adapters_.size()));
    for (const auto& adapter : adapters_) out.append(adapter->form());
    return out;
}

ISourceAdapter* SourceRegistry::adapter(const QString& id) const {
    return byId_.value(id, nullptr);
}

ISourceAdapter* SourceRegistry::adapterForKind(SourceKind kind) const {
    return byKind_.value(static_cast<int>(kind), nullptr);
}

std::optional<DetectedSource> SourceRegistry::detect(const QString& input) const {
    for (const auto& adapter : adapters_) {
        const QString id = adapter->form().id;
        if (id == QLatin1String("web")) continue;  // Fallback handled by FeedFinder.
        if (auto values = adapter->valuesFromInput(input)) {
            return DetectedSource{id, std::move(*values)};
        }
    }
    return std::nullopt;
}

QFuture<net::FetchResult> SourceRegistry::fetch(const Feed& feed,
                                                net::FetchRequest request) const {
    if (ISourceAdapter* target = adapterForKind(feed.sourceKind)) {
        return target->fetch(feed, std::move(request));
    }
    return fetcher_.fetch(std::move(request));
}

std::function<QFuture<net::FetchResult>(const Feed&, net::FetchRequest)>
SourceRegistry::transport() const {
    return [this](const Feed& feed, net::FetchRequest request) {
        return fetch(feed, std::move(request));
    };
}

bool SourceRegistry::storeSecret(SourceKind kind, qint64 feedId, const QString& secret,
                                 QString* error) const {
    if (kind != SourceKind::Imap || secret.isEmpty()) return true;
    if (keychain_ == nullptr) {
        if (error != nullptr) *error = SourceText::tr("Keychain is unavailable.");
        return false;
    }
    return keychain_->setSecret(ImapAdapter::secretKeyForFeed(feedId), secret, error);
}

bool SourceRegistry::removeSecret(SourceKind kind, qint64 feedId, QString* error) const {
    if (kind != SourceKind::Imap) return true;
    if (keychain_ == nullptr) return true;
    return keychain_->deleteSecret(ImapAdapter::secretKeyForFeed(feedId), error);
}

}  // namespace tide::services
