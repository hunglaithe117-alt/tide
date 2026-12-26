// Paints the rows of the article list and says where in a row each action is.
#pragma once

#include <QCache>
#include <QRect>
#include <QStyledItemDelegate>
#include <QTextLayout>
#include <QVector>

#include <array>
#include <memory>
#include <optional>
#include <vector>

#include "ui/list/article_list_model.h"

namespace tide::ui {

class ListCatalog;
class ThemeManager;
class ThumbnailStore;
struct Theme;

enum class ListStyle { Summary, Title, Cards };

enum class RowAction { Listen, Share, Tag, Star, MarkRead, Duplicates };

// Where everything in one article row is, in the coordinates of the row's rectangle. A null
// rectangle means the row does not have that part.
struct RowLayout {
    QRect icon;
    QRect meta;
    QRect title;    // Title and excerpt share it in the Summary style.
    QRect excerpt;  // Cards without a picture only.
    QRect image;
    QRect marks;  // Star, note and tag marks of the one-line style.
    std::array<QRect, 5> actions;  // Listen, Share, Tag, Star, MarkRead.
    QRect duplicates;
};

class ArticleDelegate : public QStyledItemDelegate {
    Q_OBJECT

public:
    static constexpr int kHeaderHeight = 34;

    ArticleDelegate(const ThemeManager* theme, const ListCatalog* catalog,
                    ThumbnailStore* thumbnails, QObject* parent = nullptr);
    ~ArticleDelegate() override;

    void setListStyle(ListStyle style);
    ListStyle listStyle() const { return style_; }

    // The action under the pointer, highlighted while painting.
    void setHover(qint64 articleId, std::optional<RowAction> action);

    RowLayout layoutRow(const QRect& rect, const ArticleRow& article) const;
    std::optional<RowAction> actionAt(const QPoint& position, const QRect& rect,
                                      const ArticleRow& article) const;
    static QString actionName(RowAction action, const ArticleListItem& item);

    int rowHeight(const ListRow& row) const;

    // Shared with the pinned heading.
    static void paintHeader(QPainter* painter, const QRect& rect, const QString& label,
                            const Theme& theme);

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;

private:
    struct RowText;

    const RowText& textFor(const ArticleRow& article, const RowLayout& layout, qint64 now,
                           const QTimeZone& zone) const;
    void paintArticle(QPainter* painter, const QStyleOptionViewItem& option,
                      const ArticleRow& article, const ArticleListModel& model) const;
    void paintActions(QPainter* painter, const ArticleListItem& item, bool isExpanded,
                      const RowLayout& layout, const Theme& theme) const;
    void paintFeedIcon(QPainter* painter, const QRect& rect, const ArticleListItem& item,
                       const Theme& theme) const;
    void updateMetrics();

    const ThemeManager* theme_;
    const ListCatalog* catalog_;
    ThumbnailStore* thumbnails_;
    ListStyle style_ = ListStyle::Summary;
    qint64 hoverId_ = 0;
    std::optional<RowAction> hoverAction_;

    QFont titleFont_;
    QFont readTitleFont_;
    QFont textFont_;
    QFont metaFont_;
    int titleLine_ = 0;
    int textLine_ = 0;
    int metaLine_ = 0;
    // Shaped text of recently painted rows; shaping is what makes painting text slow.
    mutable QCache<qint64, RowText> texts_;
};

}  // namespace tide::ui
