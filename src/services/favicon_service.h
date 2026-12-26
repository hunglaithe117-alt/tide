// Finds and stores feed icons in the background. An icon problem never affects the feed itself.
#pragma once

#include <QObject>
#include <QSet>
#include <QString>
#include <QThreadPool>
#include <QUrl>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>

#include "core/types.h"

namespace tide {
class IDiscoveryLinkExtractor;
}
namespace tide::net {
class HttpFetcher;
}
namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

class IIconDecoder;

class FaviconService : public QObject {
    Q_OBJECT

public:
    // Every reference must outlive the service.
    FaviconService(storage::StorageEngine& engine, net::HttpFetcher& fetcher,
                   const IDiscoveryLinkExtractor& links, const IIconDecoder& decoder,
                   QObject* parent = nullptr);
    ~FaviconService() override;

    // Replaces the clock, for tests.
    void setClock(std::function<qint64()> now) { now_ = std::move(now); }

    // True when the feed has no icon and was not checked today, or its icon is over 14 days old.
    static bool isDue(const Feed& feed, qint64 now);

    // Looks for an icon when one is due. Repeated calls for a feed in progress are ignored.
    void refreshIfDue(const Feed& feed);

signals:
    // `updated` is false when the stored icon was kept.
    void finished(qint64 feedId, bool updated);

private:
    struct Search {
        Feed feed;
        QVector<QUrl> candidates;
        bool pageChecked = false;
    };

    void tryNext(const std::shared_ptr<Search>& search);
    void checkSitePage(const std::shared_ptr<Search>& search);
    void store(qint64 feedId, const QByteArray& png, const QString& etag);

    storage::StorageEngine& engine_;
    net::HttpFetcher& fetcher_;
    const IDiscoveryLinkExtractor& links_;
    const IIconDecoder& decoder_;
    std::function<qint64()> now_;
    QSet<qint64> running_;
    QThreadPool workPool_;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
};

}  // namespace tide::services
