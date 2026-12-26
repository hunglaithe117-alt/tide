#include "ui/reader/article_images.h"

#include <QAbstractTextDocumentLayout>
#include <QBuffer>
#include <QImageReader>
#include <QPainter>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextList>
#include <QTextTable>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <memory>
#include <mutex>
#include <utility>

#include "services/image_cache.h"
#include "ui/widgets/icon.h"

namespace tide::ui {
namespace {

constexpr int kMaxSide = 1600;
constexpr qint64 kMaxPixels = 100'000'000;
constexpr int kAllocationLimitMb = 128;
constexpr int kMaxPixelBytes = 32 * 1024 * 1024;  // D-004.
constexpr QSizeF kUnknownSize{320, 180};
constexpr QSizeF kFailedSize{240, 44};
constexpr int kMinSide = 8;

}  // namespace

DecodedImage decodeArticleImage(const QByteArray& bytes, int maxWidth) {
    static std::once_flag limited;
    std::call_once(limited, [] { QImageReader::setAllocationLimit(kAllocationLimitMb); });

    QBuffer buffer;
    buffer.setData(bytes);
    if (!buffer.open(QIODevice::ReadOnly)) return {};
    QImageReader reader(&buffer);
    reader.setDecideFormatFromContent(true);
    static const QList<QByteArray> allowed{"png", "jpeg", "jpg", "gif", "webp", "bmp", "ico"};
    if (!allowed.contains(reader.format().toLower())) return {};
    reader.setAutoTransform(true);

    // The header is enough to refuse a small file that expands to gigabytes.
    const QSize stored = reader.size();
    if (stored.isEmpty() || qint64(stored.width()) * stored.height() > kMaxPixels) return {};
    const bool sideways = reader.transformation() & QImageIOHandler::TransformationRotate90;
    const QSize full = sideways ? stored.transposed() : stored;
    const QSize box(std::clamp(maxWidth, 1, kMaxSide), kMaxSide);
    if (full.width() > box.width() || full.height() > box.height()) {
        const QSize scaled = full.scaled(box, Qt::KeepAspectRatio).expandedTo(QSize(1, 1));
        reader.setScaledSize(sideways ? scaled.transposed() : scaled);
    }
    QImage image = reader.read();
    if (image.isNull()) return {};
    // The format the raster engine draws without converting.
    image.convertTo(image.hasAlphaChannel() ? QImage::Format_ARGB32_Premultiplied
                                            : QImage::Format_RGB32);
    return {image, full};
}

ArticleImages::ArticleImages(QTextDocument& document, services::ImageCache* cache, QObject* parent)
    : QObject(parent), document_(document), cache_(cache), pixels_(kMaxPixelBytes) {
    document_.documentLayout()->registerHandler(QTextFormat::ImageObject, this);
    // Images often arrive together; one layout serves all that came within a frame.
    relayoutTimer_.setSingleShot(true);
    relayoutTimer_.setInterval(16);
    connect(&relayoutTimer_, &QTimer::timeout, this, &ArticleImages::relayout);
    reloadTimer_.setSingleShot(true);
    reloadTimer_.setInterval(50);
    connect(&reloadTimer_, &QTimer::timeout, this, [this] {
        const QSet<QUrl> urls = std::exchange(evicted_, {});
        for (const QUrl& url : urls) {
            if (const auto entry = images_.constFind(url); entry != images_.constEnd()) {
                requestImage(url, *entry);
            }
        }
    });
    if (cache_ != nullptr) {
        connect(cache_, &services::ImageCache::imageReady, this, &ArticleImages::onBytes);
        connect(cache_, &services::ImageCache::imageFailed, this, &ArticleImages::onFailed);
    }
}

void ArticleImages::start(const QVector<QUrl>& clicked, const Theme& theme,
                          qreal devicePixelRatio) {
    ++generation_;
    theme_ = theme;
    images_.clear();
    evicted_.clear();
    resizedImages_.clear();
    if (cache_ != nullptr) cache_->dropWaiting();

    QVector<QUrl> order;
    for (QTextBlock block = document_.begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            const QTextImageFormat format = fragment.charFormat().toImageFormat();
            if (!format.isValid()) continue;
            const QUrl url(format.name());
            // Neighbouring copies of one image share a fragment, one character each.
            for (int i = 0; i < fragment.length(); ++i) {
                if (!images_.contains(url)) order.append(url);
                Entry& entry = images_[url];
                const int position = fragment.position() + i;
                entry.positions.append(position);
                entry.clicked = clicked.contains(url);
                const qreal width = format.hasProperty(QTextFormat::ImageWidth)
                                        ? std::min(format.width(), columnWidth(position))
                                        : columnWidth(position);
                entry.decodeWidth =
                    std::max(entry.decodeWidth, qRound(width * devicePixelRatio));
            }
        }
    }
    // Drop the pixels of the previous article but keep those this one shares.
    const QList<QUrl> cached = pixels_.keys();
    for (const QUrl& url : cached) {
        if (!images_.contains(url)) pixels_.remove(url);
    }
    for (const QUrl& url : std::as_const(order)) requestImage(url, images_[url]);
}

void ArticleImages::requestImage(const QUrl& url, const Entry& entry) {
    if (cache_ == nullptr) {
        images_[url].state = State::Failed;
        return;
    }
    cache_->request(url, entry.clicked ? services::ImageRequest::UserClicked
                                       : services::ImageRequest::Automatic);
}

void ArticleImages::onBytes(const QUrl& url, const QByteArray& bytes) {
    const auto entry = images_.constFind(url);
    if (entry == images_.constEnd()) return;  // An image of an earlier article.
    QtConcurrent::run([bytes, width = entry->decodeWidth] {
        return decodeArticleImage(bytes, width);
    }).then(this, [this, url, generation = generation_](const DecodedImage& decoded) {
        if (generation == generation_) onDecoded(url, decoded);
    });
}

void ArticleImages::onDecoded(const QUrl& url, const DecodedImage& decoded) {
    if (decoded.image.isNull()) {
        cache_->discard(url);
        onFailed(url);
        return;
    }
    Entry& entry = images_[url];
    const bool sizeKnown = entry.state == State::Shown && entry.fullSize == decoded.fullSize;
    entry.state = State::Shown;
    entry.fullSize = decoded.fullSize;
    pixels_.insert(url, new QImage(decoded.image), decoded.image.sizeInBytes());
    if (sizeKnown) {
        emit repaintNeeded();
        return;
    }
    resizedImages_.insert(url);
    if (!relayoutTimer_.isActive()) relayoutTimer_.start();
}

void ArticleImages::onFailed(const QUrl& url) {
    const auto entry = images_.find(url);
    if (entry == images_.end() || entry->state != State::Waiting) return;
    entry->state = State::Failed;
    resizedImages_.insert(url);
    if (!relayoutTimer_.isActive()) relayoutTimer_.start();
}

void ArticleImages::relayout() {
    emit aboutToResize();
    const QSet<QUrl> urls = std::exchange(resizedImages_, {});
    for (const QUrl& url : urls) {
        const QVector<int> positions = images_.value(url).positions;
        for (const int position : positions) document_.markContentsDirty(position, 1);
    }
    emit resized();
}

int ArticleImages::loadedCount() const {
    return static_cast<int>(std::count_if(images_.cbegin(), images_.cend(), [](const Entry& e) {
        return e.state == State::Shown;
    }));
}

int ArticleImages::failedCount() const {
    return static_cast<int>(std::count_if(images_.cbegin(), images_.cend(), [](const Entry& e) {
        return e.state == State::Failed;
    }));
}

// The room for an image at this place in the text.
qreal ArticleImages::columnWidth(int position) const {
    qreal width = document_.textWidth() - 2 * document_.documentMargin();
    if (width <= 0) return kUnknownSize.width();
    const QTextBlock block = document_.findBlock(position);
    const QTextBlockFormat format = block.blockFormat();
    int indent = format.indent();
    if (const QTextList* list = block.textList()) indent += list->format().indent();
    if (const QTextTable* table = QTextCursor(block).currentTable()) {
        width = width / table->columns() - 2 * (table->format().cellPadding() + 1);
    }
    width -= format.leftMargin() + format.rightMargin() + indent * document_.indentWidth();
    return std::max<qreal>(width, 24);
}

QSizeF ArticleImages::intrinsicSize(QTextDocument*, int position, const QTextFormat& format) {
    const QTextImageFormat image = format.toImageFormat();
    const auto entry = images_.constFind(QUrl(image.name()));
    const State state = entry == images_.constEnd() ? State::Waiting : entry->state;
    const qreal column = columnWidth(position);

    QSizeF size = kUnknownSize;
    if (state == State::Failed) {
        size = kFailedSize;
    } else {
        const bool known = state == State::Shown;
        if (known) size = entry->fullSize;
        const qreal ratio = size.height() / size.width();
        const bool hasWidth = image.hasProperty(QTextFormat::ImageWidth) && image.width() > 0;
        const bool hasHeight = image.hasProperty(QTextFormat::ImageHeight) && image.height() > 0;
        // Both declared: trust them until the real proportions are known.
        if (hasWidth && hasHeight && !known) {
            size = QSizeF(image.width(), image.height());
        } else if (hasWidth) {
            size = QSizeF(image.width(), image.width() * ratio);
        } else if (hasHeight) {
            size = QSizeF(image.height() / ratio, image.height());
        }
    }
    if (size.width() > column) size *= column / size.width();
    return size.expandedTo(QSizeF(1, 1));
}

void ArticleImages::drawObject(QPainter* painter, const QRectF& rect, QTextDocument*, int,
                               const QTextFormat& format) {
    const QTextImageFormat image = format.toImageFormat();
    const QUrl url(image.name());
    painter->save();
    if (const QImage* pixels = pixels_.object(url)) {
        painter->setRenderHint(QPainter::SmoothPixmapTransform);
        painter->drawImage(rect, *pixels);
        painter->restore();
        return;
    }
    const auto entry = images_.constFind(url);
    const State state = entry == images_.constEnd() ? State::Waiting : entry->state;
    if (state == State::Shown) {
        evicted_.insert(url);
        if (!reloadTimer_.isActive()) reloadTimer_.start();
    }
    painter->setRenderHint(QPainter::Antialiasing);
    if (rect.width() >= kMinSide && rect.height() >= kMinSide) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(theme_.raised);
        painter->drawRoundedRect(rect, 6, 6);
    }
    constexpr qreal kIcon = 20;
    if (rect.height() >= kIcon + 8 && rect.width() >= kIcon + 8) {
        const QRectF icon = state == State::Failed
                                ? QRectF(rect.left() + 12, rect.center().y() - kIcon / 2, kIcon, kIcon)
                                : QRectF(rect.center() - QPointF(kIcon / 2, kIcon / 2),
                                         QSizeF(kIcon, kIcon));
        paintIcon(painter, Icon::Image, icon, theme_.muted);
        if (state == State::Failed) {
            const QRectF line(icon.right() + 8, rect.top(), rect.right() - icon.right() - 16,
                              rect.height());
            QString text = image.stringProperty(QTextFormat::ImageAltText).simplified();
            if (text.isEmpty()) text = tr("Image not available");
            painter->setPen(theme_.muted);
            painter->drawText(line, Qt::AlignVCenter | Qt::AlignLeft,
                              painter->fontMetrics().elidedText(text, Qt::ElideRight,
                                                                qRound(line.width())));
        }
    }
    painter->restore();
}

}  // namespace tide::ui
