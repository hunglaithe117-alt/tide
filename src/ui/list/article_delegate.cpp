#include "ui/list/article_delegate.h"

#include <QApplication>
#include <QPainter>
#include <QStyle>

#include <algorithm>
#include <utility>

#include "ui/list/list_catalog.h"
#include "ui/list/thumbnail_store.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/icon.h"

namespace tide::ui {
namespace {

constexpr int kSide = 14;
constexpr int kTop = 11;
constexpr int kIconSize = 16;
constexpr int kThumbSize = 72;
constexpr int kCardImageHeight = 148;
constexpr int kActionWidth = 32;
constexpr int kActionHeight = 26;
constexpr int kActionIcon = 16;
constexpr int kTitleRowHeight = 32;
constexpr int kDuplicateRowHeight = 28;
constexpr int kDuplicateIndent = 22;
constexpr int kGap = 4;
constexpr int kCachedRows = 400;
constexpr qsizetype kMaxShapedLength = 600;
constexpr qint64 kNewForSeconds = 24 * 3600;

using Lines = std::vector<std::unique_ptr<QTextLayout>>;
using Bold = QVector<QTextLayout::FormatRange>;

Qt::LayoutDirection directionOf(const QString& text) {
    return text.isRightToLeft() ? Qt::RightToLeft : Qt::LeftToRight;
}

// Shapes one line and places it: right-to-left text starts at the right edge.
std::unique_ptr<QTextLayout> shapeLine(const QString& text, const QFont& font, int width,
                                       Qt::LayoutDirection direction, const Bold& bold) {
    auto layout = std::make_unique<QTextLayout>(text, font);
    QTextOption option(Qt::AlignLeading);
    option.setTextDirection(direction);
    option.setWrapMode(QTextOption::NoWrap);
    layout->setTextOption(option);
    layout->setFormats(bold);
    layout->setCacheEnabled(true);
    layout->beginLayout();
    QTextLine line = layout->createLine();
    if (line.isValid()) line.setLineWidth(width);
    layout->endLayout();
    return layout;
}

Bold clipped(const Bold& bold, qsizetype start, qsizetype length) {
    Bold result;
    for (QTextLayout::FormatRange range : bold) {
        const qsizetype from = std::max<qsizetype>(range.start, start);
        const qsizetype to = std::min<qsizetype>(range.start + range.length, start + length);
        if (from >= to) continue;
        range.start = static_cast<int>(from - start);
        range.length = static_cast<int>(to - from);
        result.append(range);
    }
    return result;
}

// Breaks `text` into at most `maxLines` lines, the last one cut with an ellipsis.
Lines shape(const QString& text, const QFont& font, int width, int maxLines,
            const Bold& bold = {}) {
    Lines lines;
    if (text.isEmpty() || width <= 0 || maxLines <= 0) return lines;
    const Qt::LayoutDirection direction = directionOf(text);

    QTextLayout wrapped(text, font);
    QTextOption option;
    option.setTextDirection(direction);
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    wrapped.setTextOption(option);
    wrapped.setFormats(bold);
    wrapped.beginLayout();
    while (static_cast<int>(lines.size()) < maxLines) {
        QTextLine line = wrapped.createLine();
        if (!line.isValid()) break;
        line.setLineWidth(width);
        const qsizetype start = line.textStart();
        const qsizetype length = line.textLength();
        const bool isLast = static_cast<int>(lines.size()) == maxLines - 1;
        if (isLast && start + length < text.size()) {
            // The bold parts of a snippet are wider than the metrics say, hence the margin.
            const int margin = bold.isEmpty() ? 0 : width / 20;
            const QString cut = QFontMetrics(font).elidedText(text.mid(start), Qt::ElideRight,
                                                              width - margin);
            lines.push_back(shapeLine(cut, font, width, direction,
                                      clipped(bold, start, cut.size())));
        } else {
            lines.push_back(shapeLine(text.mid(start, length).trimmed(), font, width, direction,
                                      clipped(bold, start, length)));
        }
    }
    wrapped.endLayout();
    return lines;
}

void draw(QPainter* painter, const Lines& lines, const QPoint& topLeft, int lineHeight,
          const QColor& color) {
    painter->setPen(color);
    int y = topLeft.y();
    for (const auto& line : lines) {
        line->draw(painter, QPointF(topLeft.x(), y));
        y += lineHeight;
    }
}

// Search marks the matched words with <b></b> and escapes the rest.
QString readSnippet(const QString& snippet, Bold* bold) {
    static const QString open = QStringLiteral("<b>");
    static const QString close = QStringLiteral("</b>");
    static const std::pair<QString, QChar> escapes[] = {{QStringLiteral("&lt;"), u'<'},
                                                        {QStringLiteral("&gt;"), u'>'},
                                                        {QStringLiteral("&quot;"), u'"'},
                                                        {QStringLiteral("&amp;"), u'&'}};
    QString plain;
    int start = -1;
    for (qsizetype i = 0; i < snippet.size();) {
        const QStringView rest = QStringView(snippet).mid(i);
        if (start < 0 && rest.startsWith(open)) {
            start = static_cast<int>(plain.size());
            i += open.size();
        } else if (start >= 0 && rest.startsWith(close)) {
            QTextCharFormat format;
            format.setFontWeight(QFont::Bold);
            bold->append({start, static_cast<int>(plain.size()) - start, format});
            start = -1;
            i += close.size();
        } else {
            QChar c = snippet.at(i);
            qsizetype length = 1;
            if (c == u'&') {
                for (const auto& [escaped, character] : escapes) {
                    if (!rest.startsWith(escaped)) continue;
                    c = character;
                    length = escaped.size();
                    break;
                }
            }
            i += length;
            plain += c.isSpace() ? QLatin1Char(' ') : c;
        }
    }
    return plain;
}

QString oneLine(const QString& text) { return text.left(kMaxShapedLength).simplified(); }

const ArticleListModel* modelOf(const QModelIndex& index) {
    return static_cast<const ArticleListModel*>(index.model());
}

}  // namespace

struct ArticleDelegate::RowText {
    // What it was made for.
    ArticleListItem item;
    int width = 0;
    int metaWidth = 0;
    ListStyle style = ListStyle::Summary;
    qint64 minute = 0;
    bool isDuplicate = false;

    Lines title;
    Lines excerpt;
    Lines meta;
    int metaTextWidth = 0;
};

ArticleDelegate::ArticleDelegate(const ThemeManager* theme, const ListCatalog* catalog,
                                 ThumbnailStore* thumbnails, QObject* parent)
    : QStyledItemDelegate(parent), theme_(theme), catalog_(catalog), thumbnails_(thumbnails),
      texts_(kCachedRows) {
    updateMetrics();
}

ArticleDelegate::~ArticleDelegate() = default;

void ArticleDelegate::updateMetrics() {
    const QFont base = QApplication::font();
    titleFont_ = base;
    titleFont_.setPixelSize(14);
    titleFont_.setWeight(QFont::DemiBold);
    readTitleFont_ = titleFont_;
    readTitleFont_.setWeight(QFont::Medium);
    textFont_ = base;
    textFont_.setPixelSize(12);
    metaFont_ = textFont_;
    // Fallback fonts for other scripts are taller than the metrics of the base font.
    titleLine_ = QFontMetrics(titleFont_).height() + 1;
    textLine_ = QFontMetrics(textFont_).height() + 1;
    metaLine_ = std::max(QFontMetrics(metaFont_).height(), kIconSize);
}

void ArticleDelegate::setListStyle(ListStyle style) {
    style_ = style;
    texts_.clear();
}

void ArticleDelegate::setHover(qint64 articleId, std::optional<RowAction> action) {
    hoverId_ = articleId;
    hoverAction_ = action;
}

int ArticleDelegate::rowHeight(const ListRow& row) const {
    const auto* article = std::get_if<ArticleRow>(&row);
    if (!article) return kHeaderHeight;
    if (article->isDuplicate) return kDuplicateRowHeight;
    switch (style_) {
    case ListStyle::Title:
        return kTitleRowHeight;
    case ListStyle::Cards:
        return kTop + kCardImageHeight + 2 * kGap + metaLine_ + kGap + 2 * titleLine_ + kGap
             + kActionHeight + kTop - 4;
    case ListStyle::Summary:
        break;
    }
    const int bodyHeight = std::max(2 * titleLine_ + 2 * textLine_, kThumbSize + 2);
    return kTop + metaLine_ + kGap + bodyHeight + kGap + kActionHeight + kTop - 4;
}

RowLayout ArticleDelegate::layoutRow(const QRect& rect, const ArticleRow& article) const {
    RowLayout layout;
    const ArticleListItem& item = article.item;
    const int left = rect.left() + kSide;
    const int width = rect.width() - 2 * kSide;

    const auto placeActions = [&](int top) {
        // The first icon, not its larger hit area, lines up with the text.
        int x = left - (kActionWidth - kActionIcon) / 2;
        for (QRect& action : layout.actions) {
            action = QRect(x, top, kActionWidth, kActionHeight);
            x += kActionWidth;
        }
    };
    const auto placeDuplicates = [&](int centre) {
        if (item.duplicateCount == 0 || article.isDuplicate) return;
        const QString text = QStringLiteral("+%1").arg(item.duplicateCount);
        const int badge = QFontMetrics(metaFont_).horizontalAdvance(text) + 28;
        layout.duplicates =
            QRect(rect.right() - kSide - badge + 1, centre - 10, badge, 20);
    };

    if (article.isDuplicate || style_ == ListStyle::Title) {
        const int x = left + (article.isDuplicate ? kDuplicateIndent : 0);
        layout.icon =
            QRect(x, rect.top() + (rect.height() - kIconSize) / 2, kIconSize, kIconSize);
        placeDuplicates(rect.center().y() + 1);
        int right = layout.duplicates.isNull() ? left + width : layout.duplicates.left() - 6;
        const int time = QFontMetrics(metaFont_).horizontalAdvance(QStringLiteral("00:00 AM"));
        layout.meta = QRect(right - time, rect.top(), time, rect.height());
        right = layout.meta.left() - 6;
        const int marks = item.isStarred ? 16 : 0;
        if (marks > 0) {
            layout.marks = QRect(right - marks, rect.center().y() - 6, 14, 14);
            right -= marks + 4;
        }
        const int textLeft = layout.icon.right() + 8;
        layout.title = QRect(textLeft, rect.top(), std::max(0, right - textLeft), rect.height());
    } else if (style_ == ListStyle::Cards) {
        layout.image = QRect(left, rect.top() + kTop, width, kCardImageHeight);
        int y = layout.image.bottom() + 1 + 2 * kGap;
        layout.icon = QRect(left, y + (metaLine_ - kIconSize) / 2, kIconSize, kIconSize);
        layout.meta = QRect(left + kIconSize + 7, y, width - kIconSize - 7, metaLine_);
        y += metaLine_ + kGap;
        layout.title = QRect(left, y, width, 2 * titleLine_);
        placeActions(layout.title.bottom() + 1 + kGap);
        placeDuplicates(layout.actions[0].center().y());
        const bool hasImage = !article.imageUrl.isEmpty() && thumbnails_
                           && thumbnails_->isEnabled() && !thumbnails_->hasFailed(article.imageUrl);
        if (!hasImage) layout.excerpt = layout.image.adjusted(14, 12, -14, -12);
    } else {
        int y = rect.top() + kTop;
        layout.icon = QRect(left, y + (metaLine_ - kIconSize) / 2, kIconSize, kIconSize);
        layout.meta = QRect(left + kIconSize + 7, y, width - kIconSize - 7, metaLine_);
        y += metaLine_ + kGap;
        const bool hasImage = !article.imageUrl.isEmpty() && thumbnails_
                           && thumbnails_->isEnabled() && !thumbnails_->hasFailed(article.imageUrl);
        if (hasImage) {
            layout.image =
                QRect(left + width - kThumbSize, y + 2, kThumbSize, kThumbSize);
        }
        const int bodyHeight =
            std::max(2 * titleLine_ + 2 * textLine_, hasImage ? kThumbSize + 2 : 0);
        layout.title = QRect(left, y, width - (hasImage ? kThumbSize + 12 : 0), bodyHeight);
        placeActions(layout.title.bottom() + 1 + kGap);
        placeDuplicates(layout.actions[0].center().y());
    }

    if (QApplication::isRightToLeft()) {
        const auto mirror = [&rect](QRect& part) {
            if (!part.isNull()) part = QStyle::visualRect(Qt::RightToLeft, rect, part);
        };
        for (QRect* part : {&layout.icon, &layout.meta, &layout.title, &layout.excerpt,
                            &layout.image, &layout.marks, &layout.duplicates}) {
            mirror(*part);
        }
        for (QRect& action : layout.actions) mirror(action);
    }
    return layout;
}

std::optional<RowAction> ArticleDelegate::actionAt(const QPoint& position, const QRect& rect,
                                                   const ArticleRow& article) const {
    const RowLayout layout = layoutRow(rect, article);
    if (layout.duplicates.adjusted(-4, -4, 4, 4).contains(position)
        && !layout.duplicates.isNull()) {
        return RowAction::Duplicates;
    }
    for (std::size_t i = 0; i < layout.actions.size(); ++i) {
        if (layout.actions[i].contains(position)) return static_cast<RowAction>(i);
    }
    return std::nullopt;
}

QString ArticleDelegate::actionName(RowAction action, const ArticleListItem& item) {
    switch (action) {
    case RowAction::Listen:
        return tr("Listen");
    case RowAction::Share:
        return tr("Share");
    case RowAction::Tag:
        return tr("Tags");
    case RowAction::Star:
        return item.isStarred ? tr("Remove star") : tr("Star");
    case RowAction::MarkRead:
        return item.isRead ? tr("Mark as unread") : tr("Mark as read");
    case RowAction::Duplicates:
        return item.duplicateCount == 1 ? tr("1 duplicate")
                                        : tr("%1 duplicates").arg(item.duplicateCount);
    }
    return {};
}

const ArticleDelegate::RowText& ArticleDelegate::textFor(const ArticleRow& article,
                                                         const RowLayout& layout, qint64 now,
                                                         const QTimeZone& zone) const {
    const ArticleListItem& item = article.item;
    if (const RowText* cached = texts_.object(item.id)) {
        // Strings are shared with the model, so comparing them is cheap.
        if (cached->width == layout.title.width() && cached->metaWidth == layout.meta.width()
            && cached->style == style_ && cached->minute == now / 60
            && cached->isDuplicate == article.isDuplicate && cached->item.isRead == item.isRead
            && cached->item.title == item.title && cached->item.excerpt == item.excerpt
            && cached->item.searchSnippet == item.searchSnippet
            && cached->item.feedTitle == item.feedTitle
            && cached->item.publishedAt == item.publishedAt
            && cached->excerpt.empty() == layout.excerpt.isNull()) {
            return *cached;
        }
    }

    auto* text = new RowText;
    text->item = item;
    text->width = layout.title.width();
    text->metaWidth = layout.meta.width();
    text->style = style_;
    text->minute = now / 60;
    text->isDuplicate = article.isDuplicate;

    const QString title =
        item.title.trimmed().isEmpty() ? tr("Untitled") : oneLine(item.title);
    const QString time = shortTime(item.publishedAt, now, zone);
    const QFont& titleFont = item.isRead ? readTitleFont_ : titleFont_;
    const QFontMetrics metrics(metaFont_);

    Bold bold;
    const QString excerpt = item.searchSnippet.isEmpty()
                              ? oneLine(item.excerpt)
                              : readSnippet(item.searchSnippet.left(kMaxShapedLength), &bold);

    if (article.isDuplicate || style_ == ListStyle::Title) {
        QFont compact = article.isDuplicate ? textFont_ : titleFont;
        if (!article.isDuplicate) compact.setPixelSize(13);
        text->title = shape(article.isDuplicate ? oneLine(item.feedTitle) : title, compact,
                            text->width, 1);
        text->meta = shape(time, metaFont_, text->metaWidth, 1);
        text->metaTextWidth = metrics.horizontalAdvance(time);
    } else {
        // Leave room for the NEW mark after the time.
        const int room = text->metaWidth - 40;
        const QString suffix = QStringLiteral(" · ") + time;
        const QString feed = metrics.elidedText(
            oneLine(item.feedTitle), Qt::ElideRight,
            std::max(0, room - metrics.horizontalAdvance(suffix)));
        text->meta = shape(feed + suffix, metaFont_, text->metaWidth, 1);
        text->metaTextWidth = metrics.horizontalAdvance(feed + suffix);
        text->title = shape(title, titleFont, text->width, 2);
        if (style_ == ListStyle::Summary) {
            const int left = layout.title.height() - static_cast<int>(text->title.size()) * titleLine_;
            text->excerpt = shape(excerpt, textFont_, text->width, left / textLine_, bold);
        } else if (!layout.excerpt.isNull()) {
            text->excerpt = shape(excerpt, textFont_, layout.excerpt.width(),
                                  layout.excerpt.height() / textLine_, bold);
        }
    }
    texts_.insert(item.id, text);
    return *text;
}

void ArticleDelegate::paintHeader(QPainter* painter, const QRect& rect, const QString& label,
                                  const Theme& theme) {
    painter->fillRect(rect, theme.rail);
    QFont font = QApplication::font();
    font.setPixelSize(12);
    font.setWeight(QFont::DemiBold);
    painter->setFont(font);
    painter->setPen(theme.muted);
    painter->drawText(rect.adjusted(kSide, 0, -kSide - 30, 0),
                      static_cast<int>(Qt::AlignVCenter | Qt::AlignLeading), label);
}

void ArticleDelegate::paintFeedIcon(QPainter* painter, const QRect& rect,
                                    const ArticleListItem& item, const Theme& theme) const {
    const QPixmap icon = catalog_ ? catalog_->feedIcon(item.feedId) : QPixmap();
    if (!icon.isNull()) {
        painter->drawPixmap(rect, icon);
        return;
    }
    // A feed without an icon gets its initial.
    painter->setPen(Qt::NoPen);
    painter->setBrush(theme.muted);
    painter->drawRoundedRect(rect, 4, 4);
    QFont font = metaFont_;
    font.setPixelSize(10);
    font.setWeight(QFont::Bold);
    painter->setFont(font);
    painter->setPen(theme.rail);
    const QString name = item.feedTitle.trimmed();
    painter->drawText(rect, Qt::AlignCenter,
                      name.isEmpty() ? QStringLiteral("?") : name.left(1).toUpper());
}

void ArticleDelegate::paintActions(QPainter* painter, const ArticleListItem& item, bool isExpanded,
                                   const RowLayout& layout, const Theme& theme) const {
    const bool hoversRow = hoverId_ == item.id;
    static constexpr std::array<Icon, 5> kIcons{Icon::Headphones, Icon::Share, Icon::Tag,
                                                Icon::Star, Icon::Check};
    for (std::size_t i = 0; i < layout.actions.size(); ++i) {
        const QRect& rect = layout.actions[i];
        if (rect.isNull()) continue;
        const auto action = static_cast<RowAction>(i);
        if (hoversRow && hoverAction_ == action) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(theme.border);
            painter->drawRoundedRect(rect.adjusted(2, 0, -2, 0), 6, 6);
        }
        Icon icon = kIcons[i];
        QColor color = theme.muted;
        if (action == RowAction::Star && item.isStarred) {
            icon = Icon::StarFilled;
            color = theme.star;
        }
        if (action == RowAction::Tag && item.hasTags) color = theme.accent;
        if (action == RowAction::MarkRead && item.isRead) color = theme.accent;
        const QRect inner(rect.center().x() - kActionIcon / 2 + 1,
                          rect.center().y() - kActionIcon / 2 + 1, kActionIcon, kActionIcon);
        paintIcon(painter, icon, inner, color);
    }

    if (layout.duplicates.isNull()) return;
    const bool hot = hoversRow && hoverAction_ == RowAction::Duplicates;
    painter->setPen(QPen(hot ? theme.accent : theme.border, 1));
    painter->setBrush(theme.surface);
    painter->drawRoundedRect(QRectF(layout.duplicates).adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
    painter->setFont(metaFont_);
    painter->setPen(theme.muted);
    painter->drawText(layout.duplicates.adjusted(8, 0, -18, 0), Qt::AlignCenter,
                      QStringLiteral("+%1").arg(item.duplicateCount));
    const QRect chevron(layout.duplicates.right() - 17, layout.duplicates.center().y() - 5, 12, 12);
    paintIcon(painter, isExpanded ? Icon::ChevronDown : Icon::Chevron, chevron, theme.muted);
}

void ArticleDelegate::paintArticle(QPainter* painter, const QStyleOptionViewItem& option,
                                   const ArticleRow& article,
                                   const ArticleListModel& model) const {
    const Theme& theme = themeOf(theme_);
    const ArticleListItem& item = article.item;
    const QRect& rect = option.rect;
    const bool selected = option.state.testFlag(QStyle::State_Selected);
    const bool compact = article.isDuplicate || style_ == ListStyle::Title;

    if (selected || hoverId_ == item.id) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(selected ? theme.selection : theme.raised);
        painter->drawRoundedRect(rect.adjusted(5, 2, -5, -2), 8, 8);
    }
    if (selected && option.state.testFlag(QStyle::State_HasFocus)) {
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(theme.accent, 1.5));
        painter->drawRoundedRect(QRectF(rect).adjusted(5.5, 2.5, -5.5, -2.5), 8, 8);
    }

    const RowLayout layout = layoutRow(rect, article);
    const RowText& text = textFor(article, layout, model.now(), model.zone());
    const QColor titleColor = item.isRead ? theme.dimmed : theme.text;

    // Pictures and icons of read articles fade together with the title.
    const double fade = item.isRead ? 0.6 : 1.0;
    painter->setOpacity(fade);
    paintFeedIcon(painter, layout.icon, item, theme);
    if (!layout.image.isNull()) {
        const QPixmap picture = thumbnails_ && layout.excerpt.isNull()
                                  ? thumbnails_->pixmap(article.imageUrl, layout.image.size(),
                                                        painter->device()->devicePixelRatioF())
                                  : QPixmap();
        if (picture.isNull()) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(selected || hoverId_ == item.id ? theme.border : theme.raised);
            painter->drawRoundedRect(layout.image, 8, 8);
        } else {
            painter->drawPixmap(layout.image.topLeft(), picture);
        }
    }
    painter->setOpacity(1.0);

    if (compact) {
        const int titleHeight = article.isDuplicate ? textLine_ : titleLine_;
        draw(painter, text.title,
             {layout.title.left(), rect.top() + (rect.height() - titleHeight) / 2 + 1},
             titleHeight, titleColor);
        // The time is flush with the outer edge.
        const int shift = QApplication::isRightToLeft()
                            ? 0
                            : std::max(0, layout.meta.width() - text.metaTextWidth);
        draw(painter, text.meta,
             {layout.meta.left() + shift, rect.top() + (rect.height() - textLine_) / 2 + 1},
             textLine_, theme.muted);
        if (!layout.marks.isNull()) paintIcon(painter, Icon::StarFilled, layout.marks, theme.star);
        if (!layout.duplicates.isNull()) {
            RowLayout badge;
            badge.duplicates = layout.duplicates;
            paintActions(painter, item, article.isExpanded, badge, theme);
        }
        return;
    }

    draw(painter, text.meta,
         {layout.meta.left(), layout.meta.top() + (layout.meta.height() - textLine_) / 2 + 1},
         textLine_, theme.muted);
    if (!item.isRead) {
        // Feed names can be right-to-left, in which case the text starts at the other edge.
        const bool textAtRight = !text.meta.empty()
                              && text.meta.front()->textOption().textDirection()
                                     == Qt::RightToLeft;
        const int x = textAtRight ? layout.meta.right() - text.metaTextWidth - 38
                                  : layout.meta.left() + text.metaTextWidth + 7;
        if (model.now() - item.publishedAt < kNewForSeconds) {
            QFont font = metaFont_;
            font.setPixelSize(10);
            font.setWeight(QFont::Bold);
            painter->setFont(font);
            painter->setPen(theme.fresh);
            painter->drawText(QRect(x, layout.meta.top(), 34, layout.meta.height()),
                              static_cast<int>(Qt::AlignVCenter | Qt::AlignLeft), tr("NEW"));
        } else {
            painter->setPen(Qt::NoPen);
            painter->setBrush(theme.fresh);
            painter->drawEllipse(QPointF(x + 3, layout.meta.center().y() + 1), 3, 3);
        }
    }

    draw(painter, text.title, layout.title.topLeft(), titleLine_, titleColor);
    const QPoint excerptAt =
        layout.excerpt.isNull()
            ? QPoint(layout.title.left(),
                     layout.title.top() + static_cast<int>(text.title.size()) * titleLine_ + 1)
            : layout.excerpt.topLeft();
    draw(painter, text.excerpt, excerptAt, textLine_, theme.muted);
    paintActions(painter, item, article.isExpanded, layout, theme);

    if (!selected) {
        painter->setPen(QPen(theme.border, 1));
        painter->drawLine(rect.left() + kSide, rect.bottom(), rect.right() - kSide, rect.bottom());
    }
}

void ArticleDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option,
                            const QModelIndex& index) const {
    const ArticleListModel* model = modelOf(index);
    const ListRow& row = model->row(index.row());
    painter->save();
    painter->setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    if (const auto* article = std::get_if<ArticleRow>(&row)) {
        paintArticle(painter, option, *article, *model);
    } else {
        paintHeader(painter, option.rect, std::get<DateHeaderRow>(row).group.label,
                    themeOf(theme_));
    }
    painter->restore();
}

QSize ArticleDelegate::sizeHint(const QStyleOptionViewItem&, const QModelIndex& index) const {
    // The list stretches rows to its width.
    return {1, rowHeight(modelOf(index)->row(index.row()))};
}

}  // namespace tide::ui
