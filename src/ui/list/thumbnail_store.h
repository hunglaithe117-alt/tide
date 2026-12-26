// Article pictures cropped, rounded and scaled for the list, ready to paint.
#pragma once

#include <QByteArray>
#include <QCache>
#include <QImage>
#include <QObject>
#include <QPixmap>
#include <QSet>
#include <QSize>
#include <QUrl>
#include <QVector>

#include <functional>

namespace tide::ui {

class ThumbnailStore : public QObject {
    Q_OBJECT

public:
    // Calls back on the UI thread with the encoded image, empty when it could not be had. The
    // image is as untrusted as the feed it came from.
    using Done = std::function<void(const QByteArray& bytes)>;
    using Fetch = std::function<void(const QUrl& url, Done done)>;

    explicit ThumbnailStore(QObject* parent = nullptr);

    // Without a fetcher the store stays empty and the list shows no pictures.
    void setFetcher(Fetch fetch) { fetch_ = std::move(fetch); }
    bool isEnabled() const { return fetch_ != nullptr && enabled_; }
    void setEnabled(bool enabled) { enabled_ = enabled; }

    // The picture filling `size`, or a null pixmap while it is not there; asking also requests it
    // and changed() follows. Never blocks, so painting may call it.
    QPixmap pixmap(const QString& url, const QSize& size, qreal devicePixelRatio);
    // The address did not lead to a usable picture.
    bool hasFailed(const QString& url) const { return failed_.contains(url); }

    // Decodes, crops to the middle and rounds the corners. Null for broken or oversized input.
    static QImage prepare(const QByteArray& bytes, const QSize& pixels, double radius);

signals:
    void changed();

private:
    struct Request {
        QString key;
        QString url;
        QSize pixels;
        double radius = 0;
        qreal ratio = 1;
    };

    void startNext();
    void finish(const Request& request, const QImage& image);

    Fetch fetch_;
    bool enabled_ = true;
    QCache<QString, QPixmap> cache_;  // Cost in kilobytes.
    QVector<Request> waiting_;        // The newest last: it is the one on screen.
    QSet<QString> running_;
    QSet<QString> failed_;
};

}  // namespace tide::ui
