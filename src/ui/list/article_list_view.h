// The scrolling article list: selection that skips headings, action hit areas, a pinned heading.
//
// Only a click or a key opens an article. Hovering, scrolling and rows changing under the
// selection never do.
#pragma once

#include <QElapsedTimer>
#include <QListView>
#include <QPersistentModelIndex>
#include <QTimer>

#include <optional>

#include "ui/list/article_delegate.h"

namespace tide::ui {

class IconButton;

// Repeats the current heading at the top of the list, pushed up by the next one.
class StickyHeader : public QWidget {
    Q_OBJECT

public:
    StickyHeader(const ThemeManager* theme, QWidget* parent);

    void setLabel(const QString& label);
    QString label() const { return label_; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    const ThemeManager* theme_;
    QString label_;
};

// Where the reader is in a list, so that they can be put back after it is loaded again.
struct ListBookmark {
    qint64 articleId = 0;  // The first article under the pinned heading.
    qint64 publishedAt = 0;
    int offset = 0;      // Its top edge in the viewport.
    int loadedRows = 0;  // How far the list had been loaded.
    bool atTop = false;
    std::optional<qint64> selected;
};

class ArticleListView : public QListView {
    Q_OBJECT

public:
    ArticleListView(ArticleListModel& model, ArticleDelegate& delegate, const ThemeManager* theme,
                    QWidget* parent = nullptr);

    std::optional<qint64> currentArticleId() const;
    // Selects without opening. Does nothing when the article is not loaded.
    void selectArticle(qint64 articleId);
    void setListStyle(ListStyle style);

    // Nullopt at the top with nothing selected: a fresh load looks like that already.
    std::optional<ListBookmark> bookmark() const;
    // Goes back to `place` once the model has loaded that far. Anything the reader does in the
    // meantime cancels it.
    void returnTo(const ListBookmark& place);
    void forgetBookmark() { returning_.reset(); }
    bool isReturning() const { return returning_.has_value(); }

    // Moves the selection and opens what it lands on.
    void openNext() { step(1); }
    void openPrevious() { step(-1); }

    StickyHeader* stickyHeader() const { return sticky_; }
    // Sits on the pinned heading; the owner gives it its menu.
    IconButton* optionsButton() const { return options_; }

signals:
    void articleOpened(qint64 articleId);
    void actionTriggered(qint64 articleId, RowAction action, const QPoint& globalPosition);
    void menuRequested(qint64 articleId, const QPoint& globalPosition);
    // Around the whole of a drag of a post, so that somewhere to drop it can be shown.
    void dragStarted();
    void dragEnded();

public slots:
    void updateStickyHeader();

protected:
    QModelIndex moveCursor(CursorAction action, Qt::KeyboardModifiers modifiers) override;
    void focusInEvent(QFocusEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void startDrag(Qt::DropActions supportedActions) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    bool viewportEvent(QEvent* event) override;
    void rowsAboutToBeRemoved(const QModelIndex& parent, int start, int end) override;
    // Letters are shortcuts here, not a search by title.
    void keyboardSearch(const QString&) override {}

private:
    struct Target {
        qint64 articleId = 0;
        std::optional<RowAction> action;
    };

    Target targetAt(const QPoint& position) const;
    void setHover(const Target& target);
    void step(int direction);
    void open(const QModelIndex& index, bool mayWait);
    void rememberPlace();
    void restorePlace();
    void continueReturning();
    void prefetch();

    ArticleListModel& model_;
    ArticleDelegate& delegate_;
    StickyHeader* sticky_;
    IconButton* options_;

    Target hover_;
    Target pressed_;
    // Holding an arrow key skims: only the article it stops on opens.
    QTimer openLater_;
    QElapsedTimer sinceStep_;

    QPersistentModelIndex placeRow_;
    int placeOffset_ = 0;
    bool keepsPlace_ = false;
    std::optional<ListBookmark> returning_;
};

}  // namespace tide::ui
