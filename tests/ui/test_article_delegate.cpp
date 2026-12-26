// ArticleDelegate: row geometry, hit targets and painting in the three list styles, and the mouse
// and keys of ArticleListView that depend on them.
#include <catch2/catch_test_macros.hpp>

#include <QApplication>
#include <QFocusEvent>
#include <QDateTime>
#include <QImage>
#include <QPainter>
#include <QSignalSpy>
#include <QTest>

#include <vector>

#include "services/article_actions.h"
#include "ui/list/article_delegate.h"
#include "ui/list/article_list_model.h"
#include "ui/list/article_list_view.h"
#include "ui/list/thumbnail_store.h"
#include "ui/theme.h"
#include "ui/ui_test_support.h"
#include "ui/widgets/buttons.h"

using namespace tide;
using test::waitUntil;
using ui::ArticleDelegate;
using ui::ListStyle;
using ui::RowAction;
using ui::RowLayout;

namespace {

const std::vector<ListStyle> kStyles{ListStyle::Summary, ListStyle::Title, ListStyle::Cards};
const std::vector<RowAction> kButtons{RowAction::Listen, RowAction::Share, RowAction::Tag,
                                      RowAction::Star, RowAction::MarkRead};

ui::ArticleRow makeArticle(int duplicates = 0, bool starred = false, const QString& image = {}) {
    ui::ArticleRow row;
    row.item.id = 7;
    row.item.title = QStringLiteral("A headline long enough to need two lines in a narrow pane");
    row.item.excerpt = QStringLiteral("The first words of the story, which go on for a while.");
    row.item.feedTitle = QStringLiteral("A feed with a fairly long name");
    row.item.duplicateCount = duplicates;
    row.item.isStarred = starred;
    row.imageUrl = image;
    return row;
}

QRect rowRect(const ArticleDelegate& delegate, const ui::ArticleRow& article, int width,
              int top = 0) {
    return {0, top, width, delegate.rowHeight(ui::ListRow{article})};
}

QVector<QRect> parts(const RowLayout& layout) {
    QVector<QRect> out{layout.icon,  layout.meta,       layout.title, layout.excerpt,
                       layout.image, layout.marks,      layout.duplicates};
    for (const QRect& action : layout.actions) out.append(action);
    return out;
}

// A store that will fetch but never answers: pictures are expected and not yet there.
std::unique_ptr<ui::ThumbnailStore> pendingThumbnails() {
    auto store = std::make_unique<ui::ThumbnailStore>();
    store->setFetcher([](const QUrl&, const ui::ThumbnailStore::Done&) {});
    return store;
}

int count(const QImage& image, const QRect& area, const QColor& color) {
    int found = 0;
    const QRect clipped = area.intersected(image.rect());
    for (int y = clipped.top(); y <= clipped.bottom(); ++y) {
        for (int x = clipped.left(); x <= clipped.right(); ++x) {
            const QColor pixel = image.pixelColor(x, y);
            if (std::abs(pixel.red() - color.red()) + std::abs(pixel.green() - color.green())
                    + std::abs(pixel.blue() - color.blue())
                < 24) {
                ++found;
            }
        }
    }
    return found;
}

// One view over a fixture database: a story carried by two feeds and one other article.
struct Screen {
    test::StorageFixture storage;
    services::ArticleActions actions{storage.engine(), storage.settings()};
    ui::ArticleListModel model{storage.engine()};
    ArticleDelegate delegate{nullptr, nullptr, nullptr};
    ui::ArticleListView view{model, delegate, nullptr};
    // Noon, so that posts a few minutes apart never fall on two days.
    qint64 now = QDateTime(QDate::currentDate(), QTime(12, 0)).toSecsSinceEpoch();
    qint64 story = 0;
    qint64 other = 0;

    Screen() {
        const qint64 a = test::addFeed(storage, QStringLiteral("First feed"));
        const qint64 b = test::addFeed(storage, QStringLiteral("Second feed"));
        story = add(a, QStringLiteral("story"), now - 300, QStringLiteral("same"));
        add(b, QStringLiteral("story again"), now - 200, QStringLiteral("same"));
        other = add(a, QStringLiteral("other"), now - 400, {});
        view.resize(320, 600);
        view.show();
        ui::ListQuery query;
        query.collapseDuplicates = true;
        model.setQuery(query);
        REQUIRE(waitUntil([&] { return model.state() == ui::ArticleListModel::State::Ready; }));
        view.doItemsLayout();
    }

    qint64 add(qint64 feed, const QString& title, qint64 at, const QString& hash) {
        test::ArticleSeed seed;
        seed.title = title;
        seed.publishedAt = at;
        seed.hash = hash;
        return test::addArticle(storage, feed, seed);
    }

    QRect rectOf(qint64 id) const { return view.visualRect(model.index(model.rowOf(id))); }

    RowLayout layoutOf(qint64 id) const {
        return delegate.layoutRow(rectOf(id), *model.articleAt(model.rowOf(id)));
    }

    void click(const QPoint& point) {
        QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::NoModifier, point);
    }

    QImage grab() { return view.viewport()->grab().toImage().convertToFormat(QImage::Format_RGB32); }
};

}  // namespace

// ---- Geometry

TEST_CASE("row heights follow the style, and headings and copies keep theirs",
          "[article_delegate]") {
    ArticleDelegate delegate(nullptr, nullptr, nullptr);
    CHECK(delegate.listStyle() == ListStyle::Summary);
    const ui::ListRow header = ui::DateHeaderRow{{1, QStringLiteral("Today")}};
    ui::ArticleRow copy = makeArticle();
    copy.isDuplicate = true;

    std::vector<int> heights;
    std::vector<int> copyHeights;
    for (const ListStyle style : kStyles) {
        delegate.setListStyle(style);
        CHECK(delegate.listStyle() == style);
        CHECK(delegate.rowHeight(header) == ArticleDelegate::kHeaderHeight);
        heights.push_back(delegate.rowHeight(ui::ListRow{makeArticle()}));
        copyHeights.push_back(delegate.rowHeight(ui::ListRow{copy}));
    }
    CHECK(heights[1] < heights[0]);  // Title is the compact one.
    CHECK(heights[0] < heights[2]);  // Cards are the tall one.
    CHECK(copyHeights == std::vector<int>(3, copyHeights[0]));
    CHECK(copyHeights[0] < heights[1]);
}

TEST_CASE("every part of a row lies inside it and the targets do not overlap",
          "[article_delegate]") {
    ArticleDelegate delegate(nullptr, nullptr, nullptr);
    const auto thumbnails = pendingThumbnails();
    ArticleDelegate withPictures(nullptr, nullptr, thumbnails.get());

    for (ArticleDelegate* d : {&delegate, &withPictures}) {
        for (const ListStyle style : kStyles) {
            d->setListStyle(style);
            for (const int width : {260, 310, 600}) {
                const ui::ArticleRow article =
                    makeArticle(12, true, QStringLiteral("https://img.example/a.png"));
                const QRect rect = rowRect(*d, article, width, 100);
                const RowLayout layout = d->layoutRow(rect, article);
                INFO("style " << static_cast<int>(style) << " width " << width);
                for (const QRect& part : parts(layout)) {
                    if (!part.isNull()) CHECK(rect.contains(part));
                }
                std::vector<QRect> targets{layout.duplicates};
                for (const QRect& action : layout.actions) {
                    if (!action.isNull()) targets.push_back(action);
                }
                for (std::size_t i = 0; i < targets.size(); ++i) {
                    for (std::size_t j = i + 1; j < targets.size(); ++j) {
                        CHECK_FALSE(targets[i].intersects(targets[j]));
                    }
                    CHECK_FALSE(targets[i].intersects(layout.title));
                    if (style != ListStyle::Title && !layout.image.isNull()) {
                        CHECK_FALSE(targets[i].intersects(layout.image));
                    }
                }
            }
        }
    }
}

TEST_CASE("Summary and Cards rows have five actions, Title rows none", "[article_delegate]") {
    ArticleDelegate delegate(nullptr, nullptr, nullptr);
    const ui::ArticleRow article = makeArticle(2);
    for (const ListStyle style : kStyles) {
        delegate.setListStyle(style);
        const QRect rect = rowRect(delegate, article, 310, 50);
        const RowLayout layout = delegate.layoutRow(rect, article);
        INFO("style " << static_cast<int>(style));
        for (std::size_t i = 0; i < kButtons.size(); ++i) {
            if (style == ListStyle::Title) {
                CHECK(layout.actions[i].isNull());
                continue;
            }
            const QRect target = layout.actions[i];
            REQUIRE_FALSE(target.isNull());
            CHECK(target.width() >= 26);
            CHECK(target.height() >= 26);
            for (const QPoint& point : {target.center(), target.topLeft(), target.bottomRight()}) {
                CHECK(delegate.actionAt(point, rect, article) == kButtons[i]);
            }
        }
        CHECK(delegate.actionAt(layout.duplicates.center(), rect, article)
              == RowAction::Duplicates);
        // The badge is small, so it can be missed by a little.
        CHECK(delegate.actionAt(layout.duplicates.topLeft() - QPoint(3, 3), rect, article)
              == RowAction::Duplicates);
        CHECK_FALSE(delegate.actionAt(layout.title.center(), rect, article).has_value());
        CHECK_FALSE(delegate.actionAt(layout.icon.center(), rect, article).has_value());
        CHECK_FALSE(delegate.actionAt(rect.bottomLeft() + QPoint(1, 40), rect, article)
                        .has_value());
    }
}

TEST_CASE("the duplicate badge and star mark exist only when they mean something",
          "[article_delegate]") {
    ArticleDelegate delegate(nullptr, nullptr, nullptr);
    for (const ListStyle style : kStyles) {
        delegate.setListStyle(style);
        const ui::ArticleRow alone = makeArticle(0);
        CHECK(delegate.layoutRow(rowRect(delegate, alone, 310), alone).duplicates.isNull());
        ui::ArticleRow copy = makeArticle(3);
        copy.isDuplicate = true;
        const RowLayout layout = delegate.layoutRow(rowRect(delegate, copy, 310), copy);
        CHECK(layout.duplicates.isNull());
        for (const QRect& action : layout.actions) CHECK(action.isNull());
        // Copies are indented under their article.
        const ui::ArticleRow plain = makeArticle();
        CHECK(layout.icon.left()
              > delegate.layoutRow(rowRect(delegate, plain, 310), plain).icon.left());
    }

    delegate.setListStyle(ListStyle::Title);
    const ui::ArticleRow plain = makeArticle(0, false);
    const ui::ArticleRow starred = makeArticle(0, true);
    const RowLayout without = delegate.layoutRow(rowRect(delegate, plain, 310), plain);
    const RowLayout with = delegate.layoutRow(rowRect(delegate, starred, 310), starred);
    CHECK(without.marks.isNull());
    CHECK_FALSE(with.marks.isNull());
    CHECK(with.title.width() < without.title.width());
    CHECK_FALSE(with.title.intersects(with.marks));
    CHECK_FALSE(with.marks.intersects(with.meta));
}

TEST_CASE("pictures take room only while one can be expected", "[article_delegate]") {
    const auto thumbnails = pendingThumbnails();
    ArticleDelegate delegate(nullptr, nullptr, thumbnails.get());
    const ui::ArticleRow pictured = makeArticle(0, false, QStringLiteral("https://img.example/a"));
    const ui::ArticleRow plain = makeArticle();

    const RowLayout summary = delegate.layoutRow(rowRect(delegate, pictured, 310), pictured);
    const RowLayout textOnly = delegate.layoutRow(rowRect(delegate, plain, 310), plain);
    CHECK(summary.image.size() == QSize(72, 72));
    CHECK(textOnly.image.isNull());
    CHECK(summary.title.width() < textOnly.title.width());
    CHECK_FALSE(summary.title.intersects(summary.image));

    delegate.setListStyle(ListStyle::Cards);
    const RowLayout card = delegate.layoutRow(rowRect(delegate, pictured, 310), pictured);
    const RowLayout bare = delegate.layoutRow(rowRect(delegate, plain, 310), plain);
    CHECK(card.excerpt.isNull());  // The picture is there instead.
    CHECK_FALSE(bare.excerpt.isNull());
    CHECK(bare.image.contains(bare.excerpt));
    CHECK(card.image.bottom() < card.title.top());  // Picture above the title.

    thumbnails->setEnabled(false);
    CHECK_FALSE(delegate.layoutRow(rowRect(delegate, pictured, 310), pictured).excerpt.isNull());
}

TEST_CASE("right-to-left layouts mirror the targets", "[article_delegate]") {
    ArticleDelegate delegate(nullptr, nullptr, nullptr);
    const ui::ArticleRow article = makeArticle(2);
    const QRect rect = rowRect(delegate, article, 310);
    const RowLayout ltr = delegate.layoutRow(rect, article);
    QApplication::setLayoutDirection(Qt::RightToLeft);
    const RowLayout rtl = delegate.layoutRow(rect, article);
    const auto starAt = delegate.actionAt(rtl.actions[3].center(), rect, article);
    QApplication::setLayoutDirection(Qt::LeftToRight);

    for (std::size_t i = 0; i < ltr.actions.size(); ++i) {
        CHECK(rtl.actions[i].left() - rect.left() == rect.right() - ltr.actions[i].right());
    }
    CHECK(rtl.actions[0].left() > rtl.actions[4].left());
    CHECK(rtl.icon.left() > rect.center().x());
    CHECK(rtl.duplicates.right() < rect.center().x());
    CHECK(starAt == RowAction::Star);
}

TEST_CASE("actions are named after what they will do", "[article_delegate]") {
    ArticleListItem item;
    CHECK(ArticleDelegate::actionName(RowAction::Listen, item) == "Listen");
    CHECK(ArticleDelegate::actionName(RowAction::Share, item) == "Share");
    CHECK(ArticleDelegate::actionName(RowAction::Tag, item) == "Tags");
    CHECK(ArticleDelegate::actionName(RowAction::Star, item) == "Star");
    CHECK(ArticleDelegate::actionName(RowAction::MarkRead, item) == "Mark as read");
    item.isStarred = true;
    item.isRead = true;
    item.duplicateCount = 1;
    CHECK(ArticleDelegate::actionName(RowAction::Star, item) == "Remove star");
    CHECK(ArticleDelegate::actionName(RowAction::MarkRead, item) == "Mark as unread");
    CHECK(ArticleDelegate::actionName(RowAction::Duplicates, item) == "1 duplicate");
    item.duplicateCount = 3;
    CHECK(ArticleDelegate::actionName(RowAction::Duplicates, item) == "3 duplicates");
}

// ---- Painting

TEST_CASE("painting shows the star, the hovered action and the new mark", "[article_delegate]") {
    Screen screen;
    const ui::Theme theme = ui::Theme::light();
    const RowLayout layout = screen.layoutOf(screen.other);
    const QRect star = layout.actions[3];
    const QRect row = screen.rectOf(screen.other);

    QImage before = screen.grab();
    CHECK(count(before, layout.title, theme.text) > 20);
    CHECK(count(before, star, theme.star) == 0);
    CHECK(count(before, layout.meta, theme.fresh) > 5);  // NEW: unread and recent.
    CHECK(count(before, star, theme.border) < 20);  // A few antialiased pixels of the icon.

    screen.delegate.setHover(screen.other, RowAction::Star);
    const QImage hovered = screen.grab();
    CHECK(count(hovered, star, theme.border) > 100);
    CHECK(count(hovered, row, theme.raised) > 1000);
    screen.delegate.setHover(0, std::nullopt);

    screen.actions.setStarred(screen.other, true);
    screen.actions.markRead({screen.other});
    REQUIRE(waitUntil([&] {
        const ui::ArticleRow* article = screen.model.articleAt(screen.model.rowOf(screen.other));
        return article->item.isStarred && article->item.isRead;
    }));
    const QImage after = screen.grab();
    CHECK(count(after, star, theme.star) > 10);
    CHECK(count(after, layout.meta, theme.fresh) == 0);
    // Read titles are dimmed.
    CHECK(count(after, layout.title, theme.text) < count(before, layout.title, theme.text));
    CHECK(count(after, layout.title, theme.dimmed) > 20);
}

TEST_CASE("each style paints every kind of row", "[article_delegate]") {
    Screen screen;
    screen.model.toggleDuplicates(screen.story);
    REQUIRE(waitUntil([&] { return screen.model.rowCount() == 4; }));
    const ui::Theme theme = ui::Theme::light();
    for (const ListStyle style : kStyles) {
        screen.view.setListStyle(style);
        screen.view.resize(320, 900);
        screen.view.doItemsLayout();
        const QImage image = screen.grab();
        INFO("style " << static_cast<int>(style));
        for (int row = 0; row < screen.model.rowCount(); ++row) {
            const QRect rect = screen.view.visualRect(screen.model.index(row));
            CHECK(rect.height() == screen.delegate.rowHeight(screen.model.row(row)));
            if (!image.rect().intersects(rect)) continue;
            // Something legible is drawn on top of the background.
            CHECK(count(image, rect, theme.text) + count(image, rect, theme.muted) > 10);
        }
    }
}

// ---- The view

TEST_CASE("a click on an action triggers it without opening the article", "[article_delegate]") {
    Screen screen;
    QSignalSpy acted(&screen.view, &ui::ArticleListView::actionTriggered);
    QSignalSpy opened(&screen.view, &ui::ArticleListView::articleOpened);

    for (std::size_t i = 0; i < kButtons.size(); ++i) {
        screen.click(screen.layoutOf(screen.other).actions[i].center());
        REQUIRE(acted.count() == 1);
        CHECK(acted.at(0).at(0).toLongLong() == screen.other);
        CHECK(acted.at(0).at(1).value<RowAction>() == kButtons[i]);
        acted.clear();
    }
    screen.click(screen.layoutOf(screen.story).duplicates.center());
    REQUIRE(acted.count() == 1);
    CHECK(acted.takeFirst().at(1).value<RowAction>() == RowAction::Duplicates);
    CHECK(opened.isEmpty());
    CHECK_FALSE(screen.view.currentArticleId().has_value());

    // Pressing on one action and letting go on another does nothing.
    const RowLayout layout = screen.layoutOf(screen.other);
    QTest::mousePress(screen.view.viewport(), Qt::LeftButton, Qt::NoModifier,
                      layout.actions[0].center());
    QTest::mouseRelease(screen.view.viewport(), Qt::LeftButton, Qt::NoModifier,
                        layout.actions[1].center());
    CHECK(acted.isEmpty());

    screen.click(layout.title.center());
    REQUIRE(opened.count() == 1);
    CHECK(opened.at(0).at(0).toLongLong() == screen.other);
    CHECK(screen.view.currentArticleId() == screen.other);
    CHECK(acted.isEmpty());
}

TEST_CASE("taking the focus does not move past the first post", "[article_delegate]") {
    Screen screen;
    QFocusEvent focused(QEvent::FocusIn, Qt::TabFocusReason);
    QApplication::sendEvent(&screen.view, &focused);
    CHECK_FALSE(screen.view.currentArticleId().has_value());
    screen.view.openNext();
    CHECK(screen.view.currentArticleId() == screen.story);
}

TEST_CASE("arrow keys skip headings and open and close duplicates", "[article_delegate]") {
    Screen screen;
    QSignalSpy opened(&screen.view, &ui::ArticleListView::articleOpened);
    screen.view.openNext();
    REQUIRE(opened.count() == 1);
    INFO("rows " << screen.model.rowCount() << ", opened " << opened.at(0).at(0).toLongLong()
                 << ", current " << screen.view.currentArticleId().value_or(-1) << ", story "
                 << screen.story << ", story row " << screen.model.rowOf(screen.story));
    CHECK(screen.view.currentArticleId() == screen.story);

    QTest::keyClick(&screen.view, Qt::Key_Right);
    REQUIRE(waitUntil([&] { return screen.model.rowCount() == 4; }));
    CHECK(screen.view.currentArticleId() == screen.story);
    QTest::keyClick(&screen.view, Qt::Key_Left);
    CHECK(screen.model.rowCount() == 3);
    QTest::keyClick(&screen.view, Qt::Key_Down);
    CHECK(screen.view.currentArticleId() == screen.other);
    QTest::keyClick(&screen.view, Qt::Key_Down);  // The last one.
    CHECK(screen.view.currentArticleId() == screen.other);
    QTest::keyClick(&screen.view, Qt::Key_Up);
    CHECK(screen.view.currentArticleId() == screen.story);
    QTest::keyClick(&screen.view, Qt::Key_Up);  // Not onto the heading.
    CHECK(screen.view.currentArticleId() == screen.story);
}
