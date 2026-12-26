#include "services/image_cache.h"

#include <QCryptographicHash>
#include <QFuture>
#include <QPromise>
#include <QStandardPaths>
#include <QTimer>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include "net/http_fetcher.h"
#include "services/image_disk_cache.h"
#include "services/settings_store.h"

namespace tide::services {
namespace {

constexpr int kMaxRunning = 6;
const QString kLimitKey = QStringLiteral("cache.image_max_mb");
const QString kRemoteKey = QStringLiteral("reading.load_remote_images");

bool isWebUrl(const QUrl& url) {
    return url.isValid() && !url.host().isEmpty()
           && (url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https"));
}

// The whole URL except its fragment. Query strings count: they select or sign the image.
QByteArray keyOf(const QUrl& url) {
    return QCryptographicHash::hash(url.toEncoded(QUrl::RemoveFragment), QCryptographicHash::Sha256)
        .toHex();
}

// An error or login page served with status 200 must not be stored as the image. A missing or
// generic type is common for real images.
bool mayBeImage(const net::FetchResult& result) {
    if (result.status != net::FetchStatus::Ok || result.body->isEmpty()) return false;
    const QString type = result.contentType.trimmed().toLower();
    return !type.startsWith(QLatin1String("text/"))
           && !type.startsWith(QLatin1String("application/json"))
           && !type.startsWith(QLatin1String("application/xhtml"));
}

}  // namespace

// Dedicated single-thread FIFO queue using standard synchronization primitives so ordering is
// preserved and thread hand-offs are visible to ThreadSanitizer.
struct ImageCache::DiskWorker {
    DiskWorker() : thread_([this] { run(); }) {}

    ~DiskWorker() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        cv_.notify_one();
        if (thread_.joinable()) thread_.join();
    }

    DiskWorker(const DiskWorker&) = delete;
    DiskWorker& operator=(const DiskWorker&) = delete;

    void enqueue(std::function<void()> task) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            queue_.push_back(std::move(task));
        }
        cv_.notify_one();
    }

    void waitForDone() {
        std::unique_lock<std::mutex> lock(mutex_);
        idleCv_.wait(lock, [this] { return queue_.empty() && !busy_; });
    }

private:
    void run() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this] { return stop_ || !queue_.empty(); });
                if (queue_.empty()) {
                    if (stop_) return;
                    continue;
                }
                task = std::move(queue_.front());
                queue_.pop_front();
                busy_ = true;
            }
            task();
            {
                std::lock_guard<std::mutex> lock(mutex_);
                busy_ = false;
                if (queue_.empty()) idleCv_.notify_all();
            }
        }
    }

    std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable idleCv_;
    std::deque<std::function<void()>> queue_;
    bool busy_ = false;
    bool stop_ = false;
    std::thread thread_;
};

QString ImageCache::defaultDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
           + QLatin1String("/images");
}

ImageCache::ImageCache(net::HttpFetcher& fetcher, SettingsStore& settings, const QString& directory,
                       QObject* parent)
    : QObject(parent),
      fetcher_(fetcher),
      settings_(settings),
      memory_(kMaxMemoryBytes),
      diskWorker_(std::make_unique<DiskWorker>()),
      disk_(std::make_shared<ImageDiskCache>(directory)) {
    applyLimit();
    onDisk([](ImageDiskCache& disk) { disk.scan(); });
    connect(&settings_, &SettingsStore::settingChanged, this,
            [this](const QString& key, const QVariant&) {
                if (key == kLimitKey) applyLimit();
            });
}

ImageCache::~ImageCache() {
    *alive_ = false;
    diskWorker_->waitForDone();
}

// Runs `fn(ImageDiskCache&)` on the disk thread.
template <typename Fn>
void ImageCache::onDisk(Fn&& fn) {
    auto promise = std::make_shared<QPromise<bool>>();
    QFuture<bool> future = promise->future();
    future.then(this, [this, alive = alive_](bool resized) {
        if (!*alive) return;
        if (resized) emit diskBytesChanged(disk_->totalBytes());
    });
    diskWorker_->enqueue(
        [promise = std::move(promise), disk = disk_, fn = std::forward<Fn>(fn)]() mutable {
            promise->start();
            const qint64 before = disk->totalBytes();
            fn(*disk);
            promise->addResult(disk->totalBytes() != before);
            promise->finish();
        });
}

void ImageCache::request(const QUrl& url, ImageRequest kind) {
    const QByteArray key = keyOf(url);
    if (!isWebUrl(url)) {
        QTimer::singleShot(0, this, [this, alive = alive_, url] {
            if (*alive) emit imageFailed(url);
        });
        return;
    }
    if (const QByteArray* bytes = memory_.object(key)) {
        QTimer::singleShot(0, this, [this, alive = alive_, url, copy = *bytes] {
            if (*alive) emit imageReady(url, copy);
        });
        return;
    }
    const bool mayDownload =
        kind == ImageRequest::UserClicked || settings_.value(kRemoteKey).toBool();
    if (const auto job = jobs_.find(key); job != jobs_.end()) {
        job->mayDownload = job->mayDownload || mayDownload;
        if (!job->urls.contains(url)) job->urls.append(url);
        return;
    }
    jobs_.insert(key, Job{{url}, mayDownload});
    waiting_.append(key);
    startNext();
}

void ImageCache::startNext() {
    while (running_ < kMaxRunning && !waiting_.isEmpty()) {
        const QByteArray key = waiting_.takeFirst();
        ++running_;
        auto promise = std::make_shared<QPromise<std::optional<QByteArray>>>();
        QFuture<std::optional<QByteArray>> future = promise->future();
        // Attach the continuation before enqueueing so it runs on `this`'s thread after the disk
        // read finishes, and defer emission via a zero-delay timer so request() never emits
        // synchronously even if a continuation runs inline.
        future.then(this, [this, alive = alive_, key](const std::optional<QByteArray>& stored) {
            if (!*alive) return;
            QTimer::singleShot(0, this, [this, alive, key, stored] {
                if (!*alive) return;
                if (stored) {
                    remember(key, *stored);
                    finish(key, *stored);
                } else {
                    download(key);
                }
            });
        });
        diskWorker_->enqueue([promise = std::move(promise), disk = disk_, key]() mutable {
            promise->start();
            promise->addResult(disk->read(key));
            promise->finish();
        });
    }
}

void ImageCache::download(const QByteArray& key) {
    const Job job = jobs_.value(key);
    if (!job.mayDownload) {
        finish(key, {});
        return;
    }
    net::FetchRequest request;
    request.lane = net::FetchLane::Interactive;
    request.kind = FetchKind::Image;
    request.url = job.urls.constFirst();
    request.maxBytes = net::kImageMaxBytes;
    request.acceptHeader = QStringLiteral("image/webp,image/png,image/jpeg,image/*;q=0.8,*/*;q=0.5");
    fetcher_.fetch(request)
        .then(this,
              [this, alive = alive_, key](const net::FetchResult& result) {
                  if (!*alive) return;
                  onDownloaded(key, result);
              })
        .onCanceled(this, [this, alive = alive_, key] {
            if (!*alive) return;
            finish(key, {});
        });
}

void ImageCache::onDownloaded(const QByteArray& key, const net::FetchResult& result) {
    if (!mayBeImage(result)) {
        finish(key, {});
        return;
    }
    const QByteArray bytes = *result.body;
    remember(key, bytes);
    onDisk([key, bytes](ImageDiskCache& disk) { disk.write(key, bytes); });
    finish(key, bytes);
}

void ImageCache::finish(const QByteArray& key, const QByteArray& bytes) {
    const Job job = jobs_.take(key);
    --running_;
    startNext();
    for (const QUrl& url : job.urls) {
        if (bytes.isEmpty()) {
            emit imageFailed(url);
        } else {
            emit imageReady(url, bytes);
        }
    }
}

void ImageCache::remember(const QByteArray& key, const QByteArray& bytes) {
    memory_.insert(key, new QByteArray(bytes), std::max<qsizetype>(bytes.size(), 1));
}

void ImageCache::dropWaiting() {
    for (const QByteArray& key : std::as_const(waiting_)) jobs_.remove(key);
    waiting_.clear();
}

void ImageCache::discard(const QUrl& url) {
    const QByteArray key = keyOf(url);
    memory_.remove(key);
    onDisk([key](ImageDiskCache& disk) { disk.remove(key); });
}

void ImageCache::clear() {
    memory_.clear();
    onDisk([](ImageDiskCache& disk) { disk.clear(); });
}

qint64 ImageCache::diskBytes() const {
    return disk_->totalBytes();
}

void ImageCache::waitForDisk() {
    diskWorker_->waitForDone();
}

void ImageCache::applyLimit() {
    const qint64 limit = settings_.value(kLimitKey).toLongLong() * 1024 * 1024;
    onDisk([limit](ImageDiskCache& disk) { disk.setLimit(limit); });
}

}  // namespace tide::services
