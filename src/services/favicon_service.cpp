#include "services/favicon_service.h"

#include <QDateTime>
#include <QThreadPool>
#include <QtConcurrentRun>

#include <utility>

#include "core/discovery_links.h"
#include "core/log.h"
#include "net/http_fetcher.h"
#include "services/icon_decoder.h"
#include "storage/repositories/feed_repository.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

constexpr qint64 kRefreshSeconds = 14 * 86400;
constexpr qint64 kRetrySeconds = 86400;

bool isWebUrl(const QUrl& url) {
    return url.isValid() && !url.host().isEmpty()
           && (url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https"));
}

struct Decoded {
    net::FetchStatus status = net::FetchStatus::Canceled;
    QByteArray png;
    QString etag;
};

}  // namespace

FaviconService::FaviconService(storage::StorageEngine& engine, net::HttpFetcher& fetcher,
                               const IDiscoveryLinkExtractor& links, const IIconDecoder& decoder,
                               QObject* parent)
    : QObject(parent),
      engine_(engine),
      fetcher_(fetcher),
      links_(links),
      decoder_(decoder),
      now_([] { return QDateTime::currentSecsSinceEpoch(); }) {
    workPool_.setMaxThreadCount(4);
}

FaviconService::~FaviconService() {
    alive_->store(false);
    workPool_.waitForDone();
}

bool FaviconService::isDue(const Feed& feed, qint64 now) {
    const qint64 maxAge = feed.iconBlob.isEmpty() ? kRetrySeconds : kRefreshSeconds;
    return now - feed.iconFetchedAt > maxAge;
}

void FaviconService::refreshIfDue(const Feed& feed) {
    if (running_.contains(feed.id) || !isDue(feed, now_())) return;
    running_.insert(feed.id);
    auto search = std::make_shared<Search>();
    search->feed = feed;
    const QUrl declared(feed.iconUrl);
    if (isWebUrl(declared)) search->candidates.append(declared);
    tryNext(search);
}

void FaviconService::tryNext(const std::shared_ptr<Search>& search) {
    if (search->candidates.isEmpty()) {
        if (!search->pageChecked) {
            checkSitePage(search);
        } else {
            store(search->feed.id, QByteArray(), QString());
        }
        return;
    }

    net::FetchRequest request;
    request.kind = FetchKind::Favicon;
    request.url = search->candidates.takeFirst();
    request.maxBytes = net::kFaviconMaxBytes;
    request.acceptHeader = QStringLiteral("image/*");
    // Without a stored icon a 304 would leave nothing to show.
    if (!search->feed.iconBlob.isEmpty()) request.etag = search->feed.iconEtag;
    // Dispatch decoding onto our owned pool only from a `this`-guarded UI continuation so
    // `workPool_` and `decoder_` can never be touched after `~FaviconService()` destroys them.
    fetcher_.fetch(std::move(request))
            .then(this, [this, search](const net::FetchResult& fetched) {
                if (!alive_->load()) return;
                if (fetched.status == net::FetchStatus::Canceled) {
                    // Shutting down or going to sleep: leave the feed due.
                    running_.remove(search->feed.id);
                    emit finished(search->feed.id, false);
                    return;
                }
                if (fetched.status == net::FetchStatus::NotModified) {
                    store(search->feed.id, QByteArray(), QString());
                    return;
                }
                if (fetched.status != net::FetchStatus::Ok) {
                    tryNext(search);
                    return;
                }
                (void)QtConcurrent::run(&workPool_,
                                        [decoder = &decoder_, alive = alive_, fetched] {
                                            Decoded decoded;
                                            decoded.status = fetched.status;
                                            decoded.etag = fetched.etag;
                                            if (alive->load()) {
                                                decoded.png = decoder->toIconPng(*fetched.body);
                                            }
                                            return decoded;
                                        })
                        .then(this, [this, search](const Decoded& decoded) {
                            if (!alive_->load()) return;
                            if (!decoded.png.isEmpty()) {
                                store(search->feed.id, decoded.png, decoded.etag);
                            } else {
                                tryNext(search);
                            }
                        });
            });
}

void FaviconService::checkSitePage(const std::shared_ptr<Search>& search) {
    search->pageChecked = true;
    QUrl site(search->feed.siteUrl);
    if (!isWebUrl(site)) site = QUrl(search->feed.url);
    if (!isWebUrl(site)) {
        tryNext(search);
        return;
    }
    net::FetchRequest request;
    request.kind = FetchKind::Favicon;
    request.url = site;
    request.maxBytes = net::kDiscoveryMaxBytes;
    // Dispatch link extraction onto our owned pool only from a `this`-guarded UI continuation so
    // `workPool_` and `links_` can never be touched after `~FaviconService()` destroys them.
    fetcher_.fetch(std::move(request))
            .then(this, [this, search, site](const net::FetchResult& fetched) {
                if (!alive_->load()) return;
                const QUrl fallback = site.resolved(QUrl(QStringLiteral("/favicon.ico")));
                if (fetched.status != net::FetchStatus::Ok) {
                    search->candidates = {fallback};
                    tryNext(search);
                    return;
                }
                (void)QtConcurrent::run(&workPool_,
                                        [links = &links_, alive = alive_, fetched, fallback] {
                                            QVector<QUrl> icons;
                                            if (alive->load()) {
                                                icons = links->iconLinks(
                                                        QString::fromUtf8(*fetched.body),
                                                        fetched.finalUrl);
                                                // A page can list dozens of sizes; the first few
                                                // are enough.
                                                if (icons.size() > 3) icons.resize(3);
                                            }
                                            if (!icons.contains(fallback)) icons.append(fallback);
                                            return icons;
                                        })
                        .then(this, [this, search](const QVector<QUrl>& icons) {
                            if (!alive_->load()) return;
                            search->candidates = icons;
                            tryNext(search);
                        });
            });
}

void FaviconService::store(qint64 feedId, const QByteArray& png, const QString& etag) {
    engine_.submit(storage::StoragePriority::Background,
                   [feedId, png, etag, now = now_()](storage::StorageContext& context) {
                       const auto error = storage::FeedRepository(context.db)
                                                  .recordIcon(feedId, png, etag, now);
                       if (error) {
                           core::Logger::get("db")->error("icon: {}", error->message.toStdString());
                       } else if (!png.isEmpty()) {
                           context.deltas.feedsChanged();
                       }
                       return !error && !png.isEmpty();
                   })
            .then(this, [this, feedId](bool updated) {
                running_.remove(feedId);
                emit finished(feedId, updated);
            });
}

}  // namespace tide::services
