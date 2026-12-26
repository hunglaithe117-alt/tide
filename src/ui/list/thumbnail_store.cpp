#include "ui/list/thumbnail_store.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QImageReader>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QThreadPool>

#include <algorithm>

namespace tide::ui {
namespace {

constexpr int kCacheKilobytes = 24 * 1024;
constexpr int kMaxRunning = 6;
// More than a few screens of rows: whatever was scrolled past is dropped.
constexpr int kMaxWaiting = 48;
constexpr int kMaxFailed = 5000;
constexpr double kRadius = 8;
// A picture larger than this in either direction is not worth decoding for a list row.
constexpr int kMaxSourceSide = 12'000;

}  // namespace

ThumbnailStore::ThumbnailStore(QObject* parent) : QObject(parent), cache_(kCacheKilobytes) {}

QPixmap ThumbnailStore::pixmap(const QString& url, const QSize& size, qreal devicePixelRatio) {
    if (url.isEmpty() || !isEnabled()) return {};
    const QSize pixels = size * devicePixelRatio;
    const QString key =
        QStringLiteral("%1x%2 %3").arg(pixels.width()).arg(pixels.height()).arg(url);
    if (const QPixmap* cached = cache_.object(key)) return *cached;
    if (running_.contains(key) || failed_.contains(url)) return {};

    waiting_.erase(std::remove_if(waiting_.begin(), waiting_.end(),
                                  [&key](const Request& request) { return request.key == key; }),
                   waiting_.end());
    waiting_.append({key, url, pixels, kRadius * devicePixelRatio, devicePixelRatio});
    if (waiting_.size() > kMaxWaiting) waiting_.removeFirst();
    // Not now: this is called while painting.
    QMetaObject::invokeMethod(this, &ThumbnailStore::startNext, Qt::QueuedConnection);
    return {};
}

void ThumbnailStore::startNext() {
    while (!waiting_.isEmpty() && running_.size() < kMaxRunning && isEnabled()) {
        const Request request = waiting_.takeLast();
        running_.insert(request.key);
        fetch_(QUrl(request.url), [store = QPointer<ThumbnailStore>(this),
                                   request](const QByteArray& bytes) {
            if (!store) return;
            if (bytes.isEmpty()) return store->finish(request, {});
            QThreadPool::globalInstance()->start([store, request, bytes] {
                const QImage image = prepare(bytes, request.pixels, request.radius);
                // The application outlives the pool's work; the store itself may not.
                QMetaObject::invokeMethod(
                    qApp,
                    [store, request, image] {
                        if (store) store->finish(request, image);
                    },
                    Qt::QueuedConnection);
            });
        });
    }
}

void ThumbnailStore::finish(const Request& request, const QImage& image) {
    running_.remove(request.key);
    if (image.isNull()) {
        if (failed_.size() >= kMaxFailed) failed_.clear();
        failed_.insert(request.url);
    } else {
        auto* pixmap = new QPixmap(QPixmap::fromImage(image));
        pixmap->setDevicePixelRatio(request.ratio);
        cache_.insert(request.key, pixmap,
                      std::max(1, static_cast<int>(image.sizeInBytes() / 1024)));
    }
    emit changed();
    startNext();
}

QImage ThumbnailStore::prepare(const QByteArray& bytes, const QSize& pixels, double radius) {
    if (pixels.isEmpty()) return {};
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setAutoTransform(true);
    const QSize source = reader.size();
    // A size the header does not state cannot be checked before decoding.
    if (!source.isValid() || source.width() < 8 || source.height() < 8
        || source.width() > kMaxSourceSide || source.height() > kMaxSourceSide) {
        return {};
    }
    // Rotated photos report their size before rotation, so scale to cover either way.
    const int cover = std::max(pixels.width(), pixels.height());
    const QSize wanted = reader.transformation() & QImageIOHandler::TransformationRotate90
                           ? source.scaled(cover, cover, Qt::KeepAspectRatioByExpanding)
                           : source.scaled(pixels, Qt::KeepAspectRatioByExpanding);
    if (wanted.width() < source.width()) reader.setScaledSize(wanted);
    QImage image = reader.read();
    if (image.isNull()) return {};
    image = image.scaled(pixels, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);

    QImage rounded(pixels, QImage::Format_ARGB32_Premultiplied);
    rounded.fill(Qt::transparent);
    QPainter painter(&rounded);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath shape;
    shape.addRoundedRect(QRectF(QPointF(0, 0), QSizeF(pixels)), radius, radius);
    painter.setClipPath(shape);
    painter.drawImage((pixels.width() - image.width()) / 2, (pixels.height() - image.height()) / 2,
                      image);
    return rounded;
}

}  // namespace tide::ui
