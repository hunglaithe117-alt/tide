#include "ui/reader/article_browser.h"

#include <QAbstractTextDocumentLayout>
#include <QFontDatabase>
#include <QPainter>
#include <QPaintEvent>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextTable>
#include <QWheelEvent>

#include <algorithm>

#include "core/reader_html.h"

namespace tide::ui {
namespace {

constexpr int kCodeBlock = QTextFormat::UserProperty + 1;
constexpr int kSideMargin = 32;
constexpr int kCodePadding = 14;
constexpr int kQuoteIndent = 20;
constexpr int kQtQuoteMargin = 40;  // What Qt's HTML import gives each <blockquote> level.
// A font's own line spacing already includes about this much, and Qt scales that.
constexpr double kNaturalLineHeight = 1.2;

QFont readerFont(const ReaderStyle& style) {
    QFont font = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    if (!style.fontFamily.isEmpty() && style.fontFamily != QLatin1String("-apple-system")) {
        font.setFamily(style.fontFamily);
    }
    font.setPixelSize(style.fontSizePx);
    return font;
}

bool hasImage(const QTextBlock& block) {
    for (auto it = block.begin(); !it.atEnd(); ++it) {
        if (it.fragment().charFormat().isImageFormat()) return true;
    }
    return false;
}

bool isCode(const QTextBlock& block) {
    return block.isValid() && block.blockFormat().boolProperty(kCodeBlock);
}

int quoteLevel(const QTextBlock& block) {
    return block.isValid() ? block.blockFormat().intProperty(QTextFormat::BlockQuoteLevel) : 0;
}

}  // namespace

ArticleBrowser::ArticleBrowser(services::ImageCache* cache, QWidget* parent)
    : QTextBrowser(parent), images_(new ArticleImages(*document(), cache, this)) {
    setOpenLinks(false);
    setOpenExternalLinks(false);
    setUndoRedoEnabled(false);
    setFrameShape(QFrame::NoFrame);
    setAccessibleName(tr("Article"));
    connect(this, &QTextBrowser::anchorClicked, this, [this](const QUrl& url) {
        if (const std::optional<QUrl> image = core::imageFromPlaceholderLink(url)) {
            emit imageRequested(*image);
        } else {
            emit linkActivated(url);
        }
    });
    connect(this, &QTextBrowser::highlighted, this, [this](const QUrl& url) {
        emit linkHovered(core::imageFromPlaceholderLink(url).value_or(url));
    });
    connect(images_, &ArticleImages::aboutToResize, this, &ArticleBrowser::rememberPosition);
    connect(images_, &ArticleImages::resized, this, &ArticleBrowser::restorePosition);
    connect(images_, &ArticleImages::repaintNeeded, viewport(),
            qOverload<>(&QWidget::update));
}

QVariant ArticleBrowser::loadResource(int, const QUrl&) {
    return QByteArray();
}

void ArticleBrowser::showPage(const QString& html, const ReaderStyle& style,
                              const QVector<QUrl>& clickedImages, Position position) {
    if (position == Position::Keep) rememberPosition();
    style_ = style;
    // Overrides the frame and padding the application style gives to text fields.
    setStyleSheet(QStringLiteral("QTextBrowser { background: %1; color: %2; border: none;"
                                 " border-radius: 0; padding: 0; }")
                      .arg(style.theme.surface.name(), style.theme.text.name()));
    column_ = -1;
    updateMargins();
    document()->setDocumentMargin(kSideMargin);
    document()->setDefaultFont(readerFont(style));
    document()->setDefaultStyleSheet(readerStyleSheet(style));
    setHtml(html);
    polish();
    images_->start(clickedImages, style.theme, devicePixelRatioF());
    if (position == Position::Keep) {
        restorePosition();
    } else {
        moveCursor(QTextCursor::Start);
        verticalScrollBar()->setValue(0);
    }
}

// Applies what Qt's style sheets cannot express.
void ArticleBrowser::polish() {
    QTextCursor cursor(document());
    cursor.beginEditBlock();
    const double lineHeight = 100.0 * style_.lineHeight / kNaturalLineHeight;
    bool afterCode = false;
    for (QTextBlock block = document()->begin(); block.isValid(); block = block.next()) {
        QTextBlockFormat format = block.blockFormat();
        const int quotes = format.intProperty(QTextFormat::BlockQuoteLevel);
        if (quotes > 0) {
            const int excess = quotes * (kQtQuoteMargin - kQuoteIndent);
            format.setLeftMargin(std::max(0.0, format.leftMargin() - excess));
            format.setRightMargin(std::max(0.0, format.rightMargin() - quotes * kQtQuoteMargin));
        }
        // Set for <pre>. Its long lines wrap, because one of them would widen the whole page.
        const bool code = format.nonBreakableLines();
        if (code) {
            format.setNonBreakableLines(false);
            format.setProperty(kCodeBlock, true);
            format.setLeftMargin(format.leftMargin() + kCodePadding);
            format.setRightMargin(format.rightMargin() + kCodePadding);
            format.setTopMargin(afterCode ? 0 : kCodePadding);
            const QTextBlock next = block.next();
            const bool last = !next.isValid() || !next.blockFormat().nonBreakableLines();
            format.setBottomMargin(last ? 2 * kCodePadding : 0);
        }
        // A proportional line height would also stretch the line an image stands on.
        if (!hasImage(block)) {
            format.setLineHeight(code ? 115.0 : lineHeight, QTextBlockFormat::ProportionalHeight);
        }
        afterCode = code;
        cursor.setPosition(block.position());
        cursor.setBlockFormat(format);

        QTextTable* table = cursor.currentTable();
        if (table != nullptr && table->format().border() < 0.5) {
            QTextTableFormat tableFormat = table->format();
            tableFormat.setBorder(1);
            tableFormat.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
            tableFormat.setBorderBrush(style_.theme.border);
            tableFormat.setBorderCollapse(true);
            tableFormat.setCellSpacing(0);
            tableFormat.setCellPadding(7);
            tableFormat.setBottomMargin(16);
            table->setFormat(tableFormat);
        }
    }
    cursor.endEditBlock();
}

// Centres a column of at most the configured width; the scroll bar stays at the window edge.
void ArticleBrowser::updateMargins() {
    const int side = std::max(0, (width() - style_.maxWidthPx - 2 * kSideMargin) / 2);
    if (side == column_) return;
    column_ = side;
    setViewportMargins(side, 0, side, 0);
}

void ArticleBrowser::resizeEvent(QResizeEvent* event) {
    updateMargins();
    QTextBrowser::resizeEvent(event);
}

void ArticleBrowser::wheelEvent(QWheelEvent* event) {
    if (event->modifiers().testFlag(Qt::ControlModifier)) {
        const int delta = event->angleDelta().y();
        if (delta != 0) emit zoomRequested(delta > 0 ? 1 : -1);
        event->accept();
        return;
    }
    QTextBrowser::wheelEvent(event);
}

void ArticleBrowser::pageBy(int pages) {
    QScrollBar* bar = verticalScrollBar();
    // Two lines stay visible, so the reader finds the place again.
    const int step = std::max(20, bar->pageStep() - 2 * fontMetrics().lineSpacing());
    bar->setValue(bar->value() + pages * step);
}

void ArticleBrowser::rememberPosition() {
    const QTextCursor cursor = cursorForPosition(QPoint(0, 0));
    anchor_ = cursor.position();
    anchorTop_ = verticalScrollBar()->value() == 0 ? 0 : cursorRect(cursor).top();
    if (verticalScrollBar()->value() == 0) anchor_ = -1;  // Stay at the very top.
}

void ArticleBrowser::restorePosition() {
    if (anchor_ < 0) return;
    QTextCursor cursor(document());
    cursor.setPosition(std::min(anchor_, document()->characterCount() - 1));
    QScrollBar* bar = verticalScrollBar();
    bar->setValue(bar->value() + cursorRect(cursor).top() - anchorTop_);
}

void ArticleBrowser::paintEvent(QPaintEvent* event) {
    {
        QPainter painter(viewport());
        paintDecorations(painter, event->rect());
    }
    QTextBrowser::paintEvent(event);
}

// The boxes behind code and the bars beside quotes.
void ArticleBrowser::paintDecorations(QPainter& painter, const QRect& exposed) {
    const QAbstractTextDocumentLayout* layout = document()->documentLayout();
    const int scrolled = verticalScrollBar()->value();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.translate(-horizontalScrollBar()->value(), -scrolled);

    QTextBlock block = cursorForPosition(exposed.topLeft()).block();
    while (block.previous().isValid()
           && (isCode(block.previous()) || quoteLevel(block.previous()) > 0)) {
        block = block.previous();
    }
    const qreal right = document()->textWidth() - document()->documentMargin();
    for (; block.isValid(); block = block.next()) {
        const QRectF first = layout->blockBoundingRect(block);
        if (first.top() > scrolled + exposed.bottom()) break;
        const auto lineRect = [&](const QTextBlock& b) {
            return b.layout()->boundingRect().translated(b.layout()->position());
        };
        for (int level = 1; level <= quoteLevel(block); ++level) {
            const QTextBlock next = block.next();
            const qreal bottom = quoteLevel(next) >= level
                                     ? layout->blockBoundingRect(next).top()
                                     : lineRect(block).bottom();
            painter.setBrush(style_.theme.border);
            painter.drawRect(QRectF(document()->documentMargin() + (level - 1) * kQuoteIndent,
                                    first.top(), 3, bottom - first.top()));
        }
        if (isCode(block) && !isCode(block.previous())) {
            QTextBlock last = block;
            while (isCode(last.next())) last = last.next();
            const qreal left =
                document()->documentMargin() + block.blockFormat().leftMargin() - kCodePadding;
            painter.setBrush(style_.theme.rail);
            painter.drawRoundedRect(
                QRectF(QPointF(left, lineRect(block).top() - kCodePadding),
                       QPointF(right, lineRect(last).bottom() + kCodePadding)),
                8, 8);
        }
    }
}

}  // namespace tide::ui
