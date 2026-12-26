// Article images as encoded bytes: a small cache in memory, a larger one on disk, then the network.
// Decoding belongs to the UI layer.
#pragma once

#include <QByteArray>
#include <QCache>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QUrl>

#include <memory>

namespace tide::net {
class HttpFetcher;
struct FetchResult;
}  // namespace tide::net

namespace tide::services {

class ImageDiskCache;
class SettingsStore;

enum class ImageRequest {
    Automatic,  // Uses the network only while `reading.load_remote_images` is on.
    UserClicked
};

class ImageCache : public QObject {
    Q_OBJECT

public:
    static constexpr int kMaxMemoryBytes = 32 * 1024 * 1024;

    // ~/Library/Caches/<app>/images.
    static QString defaultDirectory();

    // Both references must outlive the cache. `directory` is created when it is missing, and
    // scanned in the background.
    ImageCache(net::HttpFetcher& fetcher, SettingsStore& settings, const QString& directory,
               QObject* parent = nullptr);
    ~ImageCache() override;

    // Answers with imageReady or imageFailed, always after this call returns. Requests for an image
    // already on its way are merged.
    void request(const QUrl& url, ImageRequest kind = ImageRequest::Automatic);

    // Drops requests that have not started, without a signal, so the next article's images do not
    // wait behind them. Started downloads finish and are stored.
    void dropWaiting();

    // For bytes that turned out not to be an image: the next request downloads them again.
    void discard(const QUrl& url);

    // Empties memory and disk.
    void clear();
    qint64 diskBytes() const;
    // Blocks until queued disk work is done. For tests.
    void waitForDisk();

signals:
    void imageReady(const QUrl& url, const QByteArray& bytes);
    void imageFailed(const QUrl& url);
    void diskBytesChanged(qint64 bytes);

private:
    struct Job {
        QList<QUrl> urls;  // More than one when they differ only in the fragment.
        bool mayDownload = false;
    };

    void startNext();
    void download(const QByteArray& key);
    void onDownloaded(const QByteArray& key, const net::FetchResult& result);
    void finish(const QByteArray& key, const QByteArray& bytes);
    void remember(const QByteArray& key, const QByteArray& bytes);
    void applyLimit();
    template <typename Fn>
    void onDisk(Fn&& fn);

    net::HttpFetcher& fetcher_;
    SettingsStore& settings_;
    QCache<QByteArray, QByteArray> memory_;
    QHash<QByteArray, Job> jobs_;  // Waiting and running, by key.
    QList<QByteArray> waiting_;
    int running_ = 0;
    // One thread runs every disk operation in order, so nothing is evicted while it is read.
    struct DiskWorker;
    std::unique_ptr<DiskWorker> diskWorker_;
    std::shared_ptr<ImageDiskCache> disk_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

}  // namespace tide::services
