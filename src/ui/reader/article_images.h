// The images of the article on screen. It replaces Qt's own image drawing, which loads images on
// the UI thread and lets wide ones push the text off the page.
#pragma once

#include <QCache>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QSet>
#include <QSizeF>
#include <QTextDocument>
#include <QTextObjectInterface>
#include <QTimer>
#include <QUrl>
#include <QVector>

#include "ui/theme.h"

namespace tide::services {
class ImageCache;
}

namespace tide::ui {

struct DecodedImage {
    QImage image;     // Null when the bytes are not a usable image.
    QSize fullSize;   // Before scaling down.
};

// Thread-safe. The result is at most `maxWidth` wide and 1600 pixels on either side. Formats that
// can refer to other files (SVG) and images above 100 megapixels are refused.
DecodedImage decodeArticleImage(const QByteArray& bytes, int maxWidth = 1600);

class ArticleImages : public QObject, public QTextObjectInterface {
    Q_OBJECT
    Q_INTERFACES(QTextObjectInterface)

public:
    // `cache` may be null; every image then counts as unavailable.
    ArticleImages(QTextDocument& document, services::ImageCache* cache, QObject* parent);

    // Forgets the previous article and requests the images of the document's current content.
    // `clicked` are the ones the user asked for by hand.
    void start(const QVector<QUrl>& clicked, const Theme& theme, qreal devicePixelRatio);

    int count() const { return static_cast<int>(images_.size()); }
    int loadedCount() const;
    int failedCount() const;
    // The memory the decoded pictures take, and the most they may.
    qsizetype pixelBytes() const { return pixels_.totalCost(); }
    qsizetype pixelByteLimit() const { return pixels_.maxCost(); }

    QSizeF intrinsicSize(QTextDocument* document, int position, const QTextFormat& format) override;
    void drawObject(QPainter* painter, const QRectF& rect, QTextDocument* document, int position,
                    const QTextFormat& format) override;

signals:
    void aboutToResize();
    void resized();
    void repaintNeeded();

private:
    enum class State { Waiting, Shown, Failed };
    struct Entry {
        State state = State::Waiting;
        QSize fullSize;
        QVector<int> positions;
        int decodeWidth = 1;
        bool clicked = false;
    };

    void onBytes(const QUrl& url, const QByteArray& bytes);
    void onDecoded(const QUrl& url, const DecodedImage& decoded);
    void onFailed(const QUrl& url);
    void requestImage(const QUrl& url, const Entry& entry);
    void relayout();
    qreal columnWidth(int position) const;

    QTextDocument& document_;
    services::ImageCache* cache_;
    Theme theme_;
    QHash<QUrl, Entry> images_;
    // Increases with every start(). Work begun for an older article must not touch the document.
    quint64 generation_ = 0;
    // Pixels can be dropped and decoded again when they scroll into view; sizes are kept, so the
    // text never moves because of it.
    QCache<QUrl, QImage> pixels_;
    QSet<QUrl> evicted_;
    QSet<QUrl> resizedImages_;
    QTimer relayoutTimer_;
    QTimer reloadTimer_;
};

}  // namespace tide::ui
