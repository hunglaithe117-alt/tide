// T5.4: the pinned day heading at every scroll offset, its push by the next one, and Home/End.
#include <catch2/catch_test_macros.hpp>

#include <QDateTime>
#include <QScrollBar>
#include <QTest>
#include <QTimeZone>

#include "services/article_actions.h"
#include "ui/list/article_delegate.h"
#include "ui/list/article_list_model.h"
#include "ui/list/article_list_view.h"
#include "ui/ui_test_support.h"

using namespace tide;
using test::addArticle;
using test::addFeed;
using test::settle;
using test::waitUntil;
using Model = ui::ArticleListModel;

namespace {

const qint64 kNow =
    QDateTime(QDate(2026, 6, 15), QTime(12, 0), QTimeZone::utc()).toSecsSinceEpoch();

// Five days of twenty posts. The fourth day has one post, so that two headings come close.
struct Days {
    test::StorageFixture storage;
    Model model{storage.engine()};
    ui::ArticleDelegate delegate{nullptr, nullptr, nullptr};
    ui::ArticleListView view{model, delegate, nullptr};

    Days() {
        model.setClock([] { return kNow; }, QTimeZone::utc());
        const qint64 feed = addFeed(storage, QStringLiteral("News"));
        for (int day = 0; day < 5; ++day) {
            const int posts = day == 3 ? 1 : (day == 4 ? 39 : 20);
            for (int i = 0; i < posts; ++i) {
                addArticle(storage, feed,
                           {QStringLiteral("day %1 post %2").arg(day).arg(i),
                            kNow - day * 86400 - i * 60});
            }
        }
        view.resize(320, 500);
        view.show();
        model.setQuery({});
    }

    bool ready() {
        if (!waitUntil([this] { return model.state() == Model::State::Ready; })) return false;
        settle(storage);
        view.doItemsLayout();
        return true;
    }

    bool isHeader(int row) const { return model.articleAt(row) == nullptr; }
    QString labelOf(int row) const {
        return model.index(row).data(Qt::DisplayRole).toString();
    }
};

}  // namespace

TEST_CASE("the pinned heading names the day at the top and is pushed up by the next",
          "[sticky_headers]") {
    Days days;
    REQUIRE(days.ready());
    QVector<int> headers;
    for (int row = 0; row < days.model.rowCount(); ++row) {
        if (days.isHeader(row)) headers.append(row);
    }
    REQUIRE(headers.size() == 5);

    const int height = ui::ArticleDelegate::kHeaderHeight;
    REQUIRE(height == 34);
    QScrollBar* bar = days.view.verticalScrollBar();
    REQUIRE(bar->maximum() > 0);
    const int top = days.view.viewport()->geometry().top();
    const ui::StickyHeader* sticky = days.view.stickyHeader();

    int wrongLabels = 0;
    int wrongPositions = 0;
    int pushed = 0;
    QSet<QString> seen;
    for (int value = 0; value <= bar->maximum(); ++value) {
        bar->setValue(value);
        const QModelIndex first = days.view.indexAt(QPoint(1, 0));
        REQUIRE(first.isValid());
        int header = -1;
        int next = -1;
        for (const int row : std::as_const(headers)) {
            if (row <= first.row()) header = row;
            else if (next < 0) next = row;
        }
        int expected = top;
        if (next >= 0) {
            const int nextTop = days.view.visualRect(days.model.index(next)).top();
            if (nextTop > 0 && nextTop < height) {
                expected = top + nextTop - height;
                ++pushed;
            }
        }
        seen.insert(sticky->label());
        wrongLabels += sticky->isVisible() && sticky->label() == days.labelOf(header) ? 0 : 1;
        if (sticky->geometry().top() != expected) {
            ++wrongPositions;
            UNSCOPED_INFO("offset " << value << ": at " << sticky->geometry().top()
                                    << ", expected " << expected);
        }
        CHECK(sticky->geometry().height() == height);
        if (sticky->geometry().height() != height) break;
    }
    CHECK(wrongLabels == 0);
    CHECK(wrongPositions == 0);
    CHECK(pushed > 3 * (height - 1) / 2);  // The push really was exercised.
    CHECK(seen.size() == 5);
    settle(days.storage);
}

TEST_CASE("Home and End go to the first and last post, not to a heading", "[sticky_headers]") {
    Days days;
    REQUIRE(days.ready());
    days.view.setCurrentIndex(days.model.index(30));

    QTest::keyClick(&days.view, Qt::Key_End);
    CHECK(days.view.currentIndex().row() == days.model.rowCount() - 1);
    CHECK_FALSE(days.isHeader(days.view.currentIndex().row()));

    QTest::keyClick(&days.view, Qt::Key_Home);
    CHECK(days.view.currentIndex().row() == 1);
    CHECK_FALSE(days.isHeader(days.view.currentIndex().row()));
    settle(days.storage);
}
