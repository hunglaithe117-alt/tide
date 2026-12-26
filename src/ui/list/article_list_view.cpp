#include "ui/list/article_list_view.h"

#include <QItemSelectionModel>
#include <QContextMenuEvent>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QToolTip>
#include <QWheelEvent>

#include <algorithm>
#include <utility>

#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {

// Two steps closer together than this are a held key.
constexpr int kSkimMs = 150;

}  // namespace

StickyHeader::StickyHeader(const ThemeManager* theme, QWidget* parent)
    : QWidget(parent), theme_(theme) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    // Screen readers get the heading from the list itself.
    setFocusPolicy(Qt::NoFocus);
}

void StickyHeader::setLabel(const QString& label) {
    if (label == label_) return;
    label_ = label;
    update();
}

void StickyHeader::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    ArticleDelegate::paintHeader(&painter, rect(), label_, themeOf(theme_));
}

ArticleListView::ArticleListView(ArticleListModel& model, ArticleDelegate& delegate,
                                 const ThemeManager* theme, QWidget* parent)
    : QListView(parent), model_(model), delegate_(delegate), sticky_(new StickyHeader(theme, this)),
      options_(new IconButton(Icon::Sliders, tr("Display options"), theme, this)) {
    setAccessibleName(tr("Articles"));
    setFrameShape(QFrame::NoFrame);
    setVerticalScrollMode(ScrollPerPixel);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setSelectionMode(SingleSelection);
    setEditTriggers(NoEditTriggers);
    setDragEnabled(true);
    setDragDropMode(DragOnly);
    setMouseTracking(true);
    setItemDelegate(&delegate_);
    setModel(&model_);

    openLater_.setSingleShot(true);
    openLater_.setInterval(kSkimMs);
    connect(&openLater_, &QTimer::timeout, this, [this] { open(currentIndex(), false); });

    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this] {
        updateStickyHeader();
        prefetch();
    });
    connect(&model_, &ArticleListModel::aboutToPatch, this, &ArticleListView::rememberPlace);
    connect(&model_, &ArticleListModel::patched, this, &ArticleListView::restorePlace);
    connect(&model_, &QAbstractItemModel::modelReset, this, [this] {
        hover_ = {};
        openLater_.stop();
        updateStickyHeader();
    });
    connect(&model_, &QAbstractItemModel::rowsInserted, this, &ArticleListView::updateStickyHeader,
            Qt::QueuedConnection);
    connect(&model_, &QAbstractItemModel::rowsRemoved, this, &ArticleListView::updateStickyHeader,
            Qt::QueuedConnection);
    connect(&model_, &QAbstractItemModel::rowsMoved, this, &ArticleListView::updateStickyHeader,
            Qt::QueuedConnection);
    // The view does not follow the article it was holding in place when that one moves away.
    connect(&model_, &QAbstractItemModel::rowsAboutToBeMoved, this,
            [this](const QModelIndex&, int start, int end) {
                if (placeRow_.row() >= start && placeRow_.row() <= end) {
                    placeRow_ = QPersistentModelIndex();
                }
            });

    // Queued, so that the owner has put the list back on screen first.
    connect(&model_, &ArticleListModel::pageLoaded, this, &ArticleListView::continueReturning,
            Qt::QueuedConnection);

    options_->setFixedSize(26, 26);
    options_->setIconSizePx(15);
    updateStickyHeader();
}

std::optional<qint64> ArticleListView::currentArticleId() const {
    const ArticleRow* article = model_.articleAt(currentIndex().row());
    return article ? std::optional<qint64>(article->item.id) : std::nullopt;
}

void ArticleListView::selectArticle(qint64 articleId) {
    const int row = model_.rowOf(articleId);
    if (row >= 0) setCurrentIndex(model_.index(row));
}

void ArticleListView::setListStyle(ListStyle style) {
    rememberPlace();
    keepsPlace_ = placeRow_.isValid();
    delegate_.setListStyle(style);
    restorePlace();
    viewport()->update();
}

// ---- The pinned heading ----

void ArticleListView::updateStickyHeader() {
    const int height = ArticleDelegate::kHeaderHeight;
    const QRect area = viewport()->geometry();
    const QModelIndex top = indexAt(QPoint(1, 0));
    const int header = top.isValid() ? model_.headerRowFor(top.row()) : -1;
    sticky_->setVisible(header >= 0);
    options_->setVisible(header >= 0);
    if (header < 0) return;

    int offset = 0;
    for (int y = 1; y <= height; ++y) {
        const QModelIndex below = indexAt(QPoint(1, y));
        if (!below.isValid()) break;
        const QRect rect = visualRect(below);
        if (below.row() != header && !model_.articleAt(below.row())) {
            offset = std::min(0, rect.top() - height);
            break;
        }
        y = std::max(y, rect.bottom());
    }
    sticky_->setLabel(std::get<DateHeaderRow>(model_.row(header)).group.label);
    sticky_->setGeometry(area.left(), area.top() + offset, area.width(), height);
    options_->move(area.right() - options_->width() - 7,
                   area.top() + (height - options_->height()) / 2);
    options_->raise();
}

void ArticleListView::resizeEvent(QResizeEvent* event) {
    QListView::resizeEvent(event);
    updateStickyHeader();
}

// ---- Keeping the place while rows change ----

void ArticleListView::rememberPlace() {
    placeRow_ = QPersistentModelIndex();
    // At the very top new articles should come into view.
    keepsPlace_ = verticalScrollBar()->value() > 0;
    // The first article below the pinned heading, so that headings may come and go.
    for (int y = ArticleDelegate::kHeaderHeight; y < viewport()->height();) {
        const QModelIndex index = indexAt(QPoint(1, y));
        if (!index.isValid()) return;
        if (model_.articleAt(index.row())) {
            placeRow_ = index;
            placeOffset_ = visualRect(index).top();
            return;
        }
        y = visualRect(index).bottom() + 1;
    }
}

void ArticleListView::restorePlace() {
    doItemsLayout();
    if (keepsPlace_ && placeRow_.isValid()) {
        const int moved = visualRect(placeRow_).top() - placeOffset_;
        verticalScrollBar()->setValue(verticalScrollBar()->value() + moved);
    }
    placeRow_ = QPersistentModelIndex();
    updateStickyHeader();
}

// ---- Coming back after a reload ----

std::optional<ListBookmark> ArticleListView::bookmark() const {
    // Still on the way back: where the reader was is where they are going.
    if (returning_) return returning_;
    ListBookmark place;
    place.atTop = verticalScrollBar()->value() == 0;
    place.selected = currentArticleId();
    place.loadedRows = model_.rowCount();
    for (int y = ArticleDelegate::kHeaderHeight; y < viewport()->height();) {
        const QModelIndex index = indexAt(QPoint(1, y));
        if (!index.isValid()) break;
        if (const ArticleRow* article = model_.articleAt(index.row())) {
            place.articleId = article->item.id;
            place.publishedAt = article->item.publishedAt;
            place.offset = visualRect(index).top();
            break;
        }
        y = visualRect(index).bottom() + 1;
    }
    if (place.articleId == 0 || (place.atTop && !place.selected)) return std::nullopt;
    return place;
}

void ArticleListView::returnTo(const ListBookmark& place) {
    returning_ = place;
    continueReturning();
}

void ArticleListView::continueReturning() {
    if (!returning_) return;
    if (model_.state() == ArticleListModel::State::Failed) returning_.reset();
    if (!returning_ || model_.state() != ArticleListModel::State::Ready) return;
    const ListBookmark place = *returning_;

    int row = model_.rowOf(place.articleId);
    if (row < 0 && !place.atTop) {
        const bool ranked = model_.query().sort == SortOrder::RelevanceAsc;
        const bool ascending = model_.query().sort == SortOrder::PublishedAsc;
        const auto isPast = [&](const ArticleRow& article) {
            return ascending ? article.item.publishedAt > place.publishedAt
                             : article.item.publishedAt < place.publishedAt;
        };
        const int last = model_.nextArticle(model_.rowCount(), -1);
        const bool passed = ranked ? model_.rowCount() >= place.loadedRows
                                   : last >= 0 && isPast(*model_.articleAt(last));
        if (!passed) {
            if (model_.isLoadingMore()) return;
            if (model_.canFetchMore({})) {
                model_.fetchMore({});
                return;
            }
        }
        // The article is gone (read, collapsed or removed): the one that now stands there.
        row = last;
        for (int i = model_.nextArticle(-1, 1); !ranked && i >= 0; i = model_.nextArticle(i, 1)) {
            if (!isPast(*model_.articleAt(i))) continue;
            row = i;
            break;
        }
    }
    returning_.reset();
    doItemsLayout();
    // Selecting scrolls to the selection, so it comes before the scroll position.
    if (place.selected && model_.rowOf(*place.selected) >= 0) {
        selectArticle(*place.selected);
    }
    if (place.atTop) {
        verticalScrollBar()->setValue(0);
    } else if (row >= 0) {
        const int moved = visualRect(model_.index(row)).top() - place.offset;
        verticalScrollBar()->setValue(verticalScrollBar()->value() + moved);
    }
    updateStickyHeader();
}

void ArticleListView::wheelEvent(QWheelEvent* event) {
    returning_.reset();
    QListView::wheelEvent(event);
}

void ArticleListView::rowsAboutToBeRemoved(const QModelIndex& parent, int start, int end) {
    // Qt would select a neighbour, which the reader is not showing.
    const int current = currentIndex().row();
    if (current >= start && current <= end) {
        openLater_.stop();
        selectionModel()->clear();
    }
    QListView::rowsAboutToBeRemoved(parent, start, end);
}

void ArticleListView::prefetch() {
    const QScrollBar* bar = verticalScrollBar();
    // Two screens ahead, so that scrolling does not reach the end of what is loaded.
    if (bar->maximum() - bar->value() < 2 * viewport()->height() && model_.canFetchMore({})) {
        model_.fetchMore({});
    }
}

// ---- Keyboard ----

QModelIndex ArticleListView::moveCursor(CursorAction action, Qt::KeyboardModifiers modifiers) {
    const int current = currentIndex().row();
    const int count = model_.rowCount();
    const auto indexOr = [&](int row) { return row >= 0 ? model_.index(row) : currentIndex(); };
    switch (action) {
    case MoveHome:
        return indexOr(model_.nextArticle(-1, 1));
    case MoveEnd:
        return indexOr(model_.nextArticle(count, -1));
    case MoveUp:
    case MovePrevious:
        return indexOr(model_.nextArticle(current < 0 ? count : current, -1));
    case MoveDown:
    case MoveNext:
        return indexOr(model_.nextArticle(current, 1));
    default:
        break;
    }
    QModelIndex target = QListView::moveCursor(action, modifiers);
    if (target.isValid() && !model_.articleAt(target.row())) {
        const int next = model_.nextArticle(target.row(), 1);
        target = indexOr(next >= 0 ? next : model_.nextArticle(target.row(), -1));
    }
    return target;
}

void ArticleListView::keyPressEvent(QKeyEvent* event) {
    returning_.reset();
    const QModelIndex before = currentIndex();
    const ArticleRow* article = model_.articleAt(before.row());
    if (article && event->modifiers().testFlag(Qt::ControlModifier) == false) {
        const bool expands = event->key() == Qt::Key_Right && !article->isExpanded;
        const bool collapses = event->key() == Qt::Key_Left && article->isExpanded;
        if ((expands || collapses) && article->item.duplicateCount > 0) {
            model_.toggleDuplicates(article->item.id);
            return;
        }
    }
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        // Usually "open in the browser", which is the window's command.
        event->ignore();
        return;
    }
    QListView::keyPressEvent(event);
    if (currentIndex() != before) open(currentIndex(), true);
}

void ArticleListView::step(int direction) {
    returning_.reset();
    const int current = currentIndex().row();
    const int from = current < 0 && direction < 0 ? model_.rowCount() : current;
    const int next = model_.nextArticle(from, direction);
    if (next < 0) return;
    setCurrentIndex(model_.index(next));
    open(currentIndex(), true);
}

void ArticleListView::open(const QModelIndex& index, bool mayWait) {
    const ArticleRow* article = model_.articleAt(index.row());
    if (!article) return;
    const bool skimming = mayWait && sinceStep_.isValid() && sinceStep_.elapsed() < kSkimMs;
    if (mayWait) sinceStep_.start();
    if (skimming) {
        openLater_.start();
        return;
    }
    openLater_.stop();
    emit articleOpened(article->item.id);
}

// ---- Mouse ----

ArticleListView::Target ArticleListView::targetAt(const QPoint& position) const {
    if (sticky_->isVisible() && sticky_->geometry().contains(viewport()->mapToParent(position))) {
        return {};
    }
    const QModelIndex index = indexAt(position);
    const ArticleRow* article = model_.articleAt(index.row());
    if (!article) return {};
    return {article->item.id, delegate_.actionAt(position, visualRect(index), *article)};
}

void ArticleListView::setHover(const Target& target) {
    if (target.articleId == hover_.articleId && target.action == hover_.action) return;
    const qint64 previous = hover_.articleId;
    hover_ = target;
    delegate_.setHover(target.articleId, target.action);
    for (const qint64 id : {previous, target.articleId}) {
        const int row = model_.rowOf(id);
        if (row >= 0) viewport()->update(visualRect(model_.index(row)));
    }
}

void ArticleListView::focusInEvent(QFocusEvent* event) {
    const bool had = currentIndex().isValid();
    QListView::focusInEvent(event);
    // Qt picks a row for a list that takes the focus, without opening it. "Next" would then start
    // from that row and skip the first post.
    if (!had && selectionModel() != nullptr) selectionModel()->clearCurrentIndex();
}

void ArticleListView::mousePressEvent(QMouseEvent* event) {
    returning_.reset();
    pressed_ = targetAt(event->position().toPoint());
    // A press under the pinned heading or on an action must not change the selection.
    if (pressed_.articleId == 0 || pressed_.action) {
        event->accept();
        return;
    }
    QListView::mousePressEvent(event);
}

void ArticleListView::mouseMoveEvent(QMouseEvent* event) {
    if (event->buttons() == Qt::NoButton) setHover(targetAt(event->position().toPoint()));
    if (event->buttons() != Qt::NoButton && (pressed_.articleId == 0 || pressed_.action)) return;
    QListView::mouseMoveEvent(event);
}

void ArticleListView::startDrag(Qt::DropActions supportedActions) {
    emit dragStarted();
    QListView::startDrag(supportedActions);  // Returns once the post is dropped or let go.
    emit dragEnded();
}

void ArticleListView::mouseReleaseEvent(QMouseEvent* event) {
    const Target pressed = std::exchange(pressed_, {});
    const Target released = targetAt(event->position().toPoint());
    const bool same = pressed.articleId != 0 && released.articleId == pressed.articleId;
    if (pressed.action || pressed.articleId == 0) {
        event->accept();
        if (event->button() == Qt::LeftButton && same && released.action == pressed.action) {
            emit actionTriggered(pressed.articleId, *pressed.action,
                                 event->globalPosition().toPoint());
        }
        return;
    }
    QListView::mouseReleaseEvent(event);
    if (event->button() == Qt::LeftButton && same) {
        const int row = model_.rowOf(pressed.articleId);
        if (row >= 0) open(model_.index(row), false);
    }
}

void ArticleListView::mouseDoubleClickEvent(QMouseEvent* event) {
    // Two quick clicks on an action are two clicks.
    mousePressEvent(event);
}

void ArticleListView::contextMenuEvent(QContextMenuEvent* event) {
    QModelIndex index = currentIndex();
    QPoint position = event->globalPos();
    if (event->reason() == QContextMenuEvent::Mouse) {
        index = indexAt(event->pos());
    } else if (index.isValid()) {
        position = viewport()->mapToGlobal(visualRect(index).center());
    }
    if (const ArticleRow* article = model_.articleAt(index.row())) {
        emit menuRequested(article->item.id, position);
    }
}

bool ArticleListView::viewportEvent(QEvent* event) {
    if (event->type() == QEvent::Leave) {
        setHover({});
    } else if (event->type() == QEvent::ToolTip) {
        const auto* help = static_cast<QHelpEvent*>(event);
        const Target target = targetAt(help->pos());
        const ArticleRow* article = model_.articleAt(model_.rowOf(target.articleId));
        if (article && target.action) {
            QToolTip::showText(help->globalPos(),
                               ArticleDelegate::actionName(*target.action, article->item), this);
        } else {
            QToolTip::hideText();
        }
        return true;
    }
    return QListView::viewportEvent(event);
}

}  // namespace tide::ui
