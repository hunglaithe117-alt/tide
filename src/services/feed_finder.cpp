#include "services/feed_finder.h"

#include <QPromise>
#include <QThreadPool>
#include <QtConcurrentRun>

#include <utility>

#include "core/discovery_links.h"
#include "core/feed_parser.h"
#include "core/url.h"
#include "net/http_fetcher.h"

namespace tide::services {
namespace {

constexpr int kDiscoveryTimeoutMs = 15'000;
constexpr int kMaxCandidates = 8;

const char* const kWellKnownPaths[] = {"/feed",     "/feed.xml",  "/rss.xml",
                                       "/atom.xml", "/index.xml", "/feed.json"};

}  // namespace

// One address, downloaded and looked at.
struct FeedFinder::Probe {
    net::FetchStatus status = net::FetchStatus::Canceled;
    QString error;
    std::optional<DiscoveredFeed> feed;
    QUrl finalUrl;
    QVector<QUrl> links;  // Feeds the page advertises, when it is not a feed itself.
};

struct FeedFinder::Search {
    QPromise<DiscoveryResult> promise;
    QVector<DiscoveredFeed> found;
    QVector<qint64> requestIds;
    bool finished = false;
};

FeedFinder::FeedFinder(net::HttpFetcher& fetcher, const IDiscoveryLinkExtractor& links,
                       QObject* parent)
    : QObject(parent), fetcher_(fetcher), links_(links) {
    parsePool_.setMaxThreadCount(4);
}

FeedFinder::~FeedFinder() {
    alive_->store(false);
    cancel();
    parsePool_.waitForDone();
}

QUrl FeedFinder::urlFromInput(const QString& input) {
    QString text = input.trimmed();
    if (text.startsWith(QLatin1String("feed://"), Qt::CaseInsensitive)) {
        text = QStringLiteral("https://") + text.mid(7);
    } else if (text.startsWith(QLatin1String("feed:"), Qt::CaseInsensitive)) {
        text = text.mid(5);
    }
    if (text.isEmpty()) return {};
    if (!text.contains(QLatin1String("://"))) text.prepend(QLatin1String("https://"));
    const QUrl url(text, QUrl::TolerantMode);
    const bool isWeb = url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https");
    // A bare word such as "news" is a search term, not a host.
    const QString host = url.host();
    const bool looksLikeHost = host.contains(QLatin1Char('.')) || host.contains(QLatin1Char(':'))
                               || host == QLatin1String("localhost");
    return url.isValid() && isWeb && looksLikeHost ? url : QUrl();
}

QFuture<DiscoveryResult> FeedFinder::find(const QString& input) {
    cancel();
    auto search = std::make_shared<Search>();
    search->promise.start();
    QFuture<DiscoveryResult> future = search->promise.future();
    current_ = search;

    const QUrl url = urlFromInput(input);
    if (!url.isValid()) {
        finish(search, tr("Enter a web address, such as example.com."));
        return future;
    }
    QVector<QUrl> fromHooks;
    for (const CandidateHook& hook : hooks_) fromHooks += hook(url);

    const bool guessedHttps = !input.contains(QLatin1String("://"));
    probeCandidates(search, fromHooks,
                    [this, search, url, guessedHttps] { probePage(search, url, guessedHttps); });
    return future;
}

void FeedFinder::cancel() {
    const std::shared_ptr<Search> search = std::exchange(current_, nullptr);
    if (!search || search->finished) return;
    search->finished = true;
    for (const qint64 id : std::as_const(search->requestIds)) fetcher_.cancel(id);
    DiscoveryResult result;
    result.canceled = true;
    search->promise.addResult(std::move(result));
    search->promise.finish();
}

void FeedFinder::finish(const std::shared_ptr<Search>& search, const QString& error) {
    if (search->finished) return;
    search->finished = true;
    if (current_ == search) current_.reset();
    DiscoveryResult result;
    result.feeds = search->found;
    if (result.feeds.isEmpty()) result.error = error;
    search->promise.addResult(std::move(result));
    search->promise.finish();
}

QFuture<FeedFinder::Probe> FeedFinder::probe(const std::shared_ptr<Search>& search,
                                             const QUrl& url) {
    net::FetchRequest request;
    request.requestId = fetcher_.nextRequestId();
    request.lane = net::FetchLane::Interactive;
    request.kind = FetchKind::Discovery;
    request.url = url;
    request.maxBytes = net::kDiscoveryMaxBytes;
    request.hardTimeoutMs = kDiscoveryTimeoutMs;
    search->requestIds.append(request.requestId);

    auto promise = std::make_shared<QPromise<Probe>>();
    promise->start();
    QFuture<Probe> result = promise->future();

    // Dispatch parsing onto our owned pool only from a `this`-guarded UI continuation so
    // `parsePool_` and `links_` can never be touched after `~FeedFinder()` destroys them.
    fetcher_.fetch(std::move(request))
            .then(this, [this, promise, links = &links_, alive = alive_](
                                const net::FetchResult& fetched) {
                if (!alive->load() || fetched.status != net::FetchStatus::Ok) {
                    Probe probe;
                    probe.status = fetched.status;
                    probe.error = fetched.errorMessage;
                    probe.finalUrl = fetched.finalUrl;
                    promise->addResult(std::move(probe));
                    promise->finish();
                    return;
                }
                (void)QtConcurrent::run(&parsePool_, [promise, links, alive, fetched] {
                    Probe probe;
                    probe.status = fetched.status;
                    probe.error = fetched.errorMessage;
                    probe.finalUrl = fetched.finalUrl;
                    if (alive->load()) {
                        HttpMeta meta;
                        meta.finalUrl = fetched.finalUrl;
                        meta.contentType = fetched.contentType;
                        const ParseResult parsed = core::FeedParser::parse(*fetched.body, meta);
                        if (parsed.ok) {
                            DiscoveredFeed feed;
                            feed.url = fetched.finalUrl;
                            feed.title = parsed.feed.title;
                            feed.format = parsed.format;
                            feed.itemCount = static_cast<int>(parsed.feed.items.size());
                            probe.feed = feed;
                        } else if (alive->load()) {
                            probe.links = links->feedLinks(QString::fromUtf8(*fetched.body),
                                                           fetched.finalUrl);
                        }
                    }
                    promise->addResult(std::move(probe));
                    promise->finish();
                });
            });
    return result;
}

void FeedFinder::probePage(const std::shared_ptr<Search>& search, const QUrl& url,
                           bool mayTryHttp) {
    probe(search, url).then(this, [this, search, url, mayTryHttp](const Probe& page) {
        if (search->finished) return;
        if (page.status == net::FetchStatus::NetworkError && mayTryHttp) {
            QUrl plain = url;
            plain.setScheme(QStringLiteral("http"));
            probePage(search, plain, false);
            return;
        }
        if (page.feed) {
            search->found.append(*page.feed);
            finish(search, QString());
            return;
        }
        if (page.status != net::FetchStatus::Ok) {
            finish(search, page.error);
            return;
        }
        probeCandidates(search, page.links, [this, search, base = page.finalUrl] {
            QVector<QUrl> guesses;
            for (const char* path : kWellKnownPaths) {
                guesses.append(base.resolved(QUrl(QString::fromLatin1(path))));
            }
            probeCandidates(search, guesses, [this, search] {
                finish(search, tr("No feed was found at this address."));
            });
        });
    });
}

void FeedFinder::probeCandidates(const std::shared_ptr<Search>& search, QVector<QUrl> candidates,
                                 std::function<void()> whenNoneWork) {
    if (candidates.size() > kMaxCandidates) candidates.resize(kMaxCandidates);
    if (candidates.isEmpty()) {
        whenNoneWork();
        return;
    }

    // Collect probes directly on `this` (UI thread) rather than QtFuture::whenAll, avoiding
    // uninstrumented QtPrivate::WhenAllContext cross-thread hand-overs under TSan.
    struct BatchState {
        QVector<std::optional<Probe>> results;
        int remaining = 0;
        std::function<void()> whenNoneWork;
    };
    auto batch = std::make_shared<BatchState>();
    batch->results.resize(candidates.size());
    batch->remaining = static_cast<int>(candidates.size());
    batch->whenNoneWork = std::move(whenNoneWork);

    for (qsizetype i = 0; i < candidates.size(); ++i) {
        probe(search, candidates.at(i))
            .then(this, [this, search, batch, i](const Probe& result) {
                if (search->finished) return;
                batch->results[i] = result;
                if (--batch->remaining > 0) return;

                // Several links often lead to one feed; preserve candidate order while deduping.
                QSet<QString> seen;
                for (const std::optional<Probe>& slot : std::as_const(batch->results)) {
                    if (!slot || !slot->feed) continue;
                    const QString key = core::canonicalUrlKey(slot->feed->url.toString());
                    if (seen.contains(key)) continue;
                    seen.insert(key);
                    search->found.append(*slot->feed);
                }
                if (search->found.isEmpty()) {
                    if (batch->whenNoneWork) batch->whenNoneWork();
                } else {
                    finish(search, QString());
                }
            });
    }
}

}  // namespace tide::services
