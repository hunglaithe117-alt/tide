// Turns whatever the user typed into feeds they can subscribe to.
#pragma once

#include <QFuture>
#include <QObject>
#include <QSet>
#include <QString>
#include <QThreadPool>
#include <QUrl>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>

namespace tide {
class IDiscoveryLinkExtractor;
}
namespace tide::net {
class HttpFetcher;
}

namespace tide::services {

struct DiscoveredFeed {
    QUrl url;  // After redirects.
    QString title;
    QString format;  // ParseResult::format.
    int itemCount = 0;
};

struct DiscoveryResult {
    QVector<DiscoveredFeed> feeds;
    QString error;  // Set only when `feeds` is empty. Fit to show to the user.
    bool canceled = false;
};

class FeedFinder : public QObject {
    Q_OBJECT

public:
    // Maps a page address to feed addresses a source adapter knows about, such as a video channel.
    using CandidateHook = std::function<QVector<QUrl>(const QUrl&)>;

    // Both references must outlive the finder.
    FeedFinder(net::HttpFetcher& fetcher, const IDiscoveryLinkExtractor& links,
               QObject* parent = nullptr);
    ~FeedFinder() override;

    void addHook(CandidateHook hook) { hooks_.append(std::move(hook)); }

    // Every returned feed has been downloaded and parsed. Order: adapter matches or the address
    // itself, then the page's <link> elements, then well-known paths; later steps run only when the
    // earlier ones find nothing. A new search cancels the previous one.
    QFuture<DiscoveryResult> find(const QString& input);
    void cancel();

    // Accepts "example.com", "feed://…" and surrounding spaces. Invalid for anything that is not
    // http(s).
    static QUrl urlFromInput(const QString& input);

private:
    struct Probe;
    struct Search;

    QFuture<Probe> probe(const std::shared_ptr<Search>& search, const QUrl& url);
    void probePage(const std::shared_ptr<Search>& search, const QUrl& url, bool mayTryHttp);
    void probeCandidates(const std::shared_ptr<Search>& search, QVector<QUrl> candidates,
                         std::function<void()> whenNoneWork);
    void finish(const std::shared_ptr<Search>& search, const QString& error);

    net::HttpFetcher& fetcher_;
    const IDiscoveryLinkExtractor& links_;
    QVector<CandidateHook> hooks_;
    std::shared_ptr<Search> current_;
    QThreadPool parsePool_;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
};

}  // namespace tide::services
