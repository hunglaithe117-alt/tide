// The scrolling article text. It loads nothing by itself: images come from ArticleImages, and links
// are reported, not followed.
#pragma once

#include <QTextBrowser>
#include <QUrl>
#include <QVector>

#include "ui/reader/article_images.h"
#include "ui/reader/reader_document.h"

namespace tide::ui {

class ArticleBrowser : public QTextBrowser {
    Q_OBJECT

public:
    explicit ArticleBrowser(services::ImageCache* cache, QWidget* parent = nullptr);

    enum class Position { Top, Keep };
    // `html` comes from readerPageHtml().
    void showPage(const QString& html, const ReaderStyle& style, const QVector<QUrl>& clickedImages,
                  Position position);
    void pageBy(int pages);

    const ArticleImages& images() const { return *images_; }

signals:
    void linkActivated(const QUrl& url);
    void imageRequested(const QUrl& url);  // A "Click to load" placeholder.
    void linkHovered(const QUrl& url);     // Empty when the pointer leaves the link.
    void zoomRequested(int steps);

protected:
    // Everything Qt might load, such as a file:// style sheet, is refused.
    QVariant loadResource(int type, const QUrl& name) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;

private:
    void polish();
    void updateMargins();
    void rememberPosition();
    void restorePosition();
    void paintDecorations(QPainter& painter, const QRect& exposed);

    ReaderStyle style_;
    ArticleImages* images_;
    int column_ = -1;
    int anchor_ = 0;        // The first visible character, and where its line is.
    int anchorTop_ = 0;
};

}  // namespace tide::ui
