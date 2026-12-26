// TagPicker: listing, filtering, creating, adding and removing an article's tags, by keyboard and
// mouse, and from the two places that open it.
#include <catch2/catch_test_macros.hpp>

#include <QAccessible>
#include <QDateTime>
#include <QLineEdit>
#include <QListWidget>
#include <QPointer>
#include <QScreen>
#include <QSignalSpy>
#include <QTest>
#include <QTextBrowser>

#include "services/article_actions.h"
#include "services/library.h"
#include "storage/storage_engine.h"
#include "ui/app_context.h"
#include "ui/article_pane.h"
#include "ui/list/article_delegate.h"
#include "ui/list/article_list_model.h"
#include "ui/list/article_list_view.h"
#include "ui/reader/tag_picker.h"
#include "ui/reader_pane.h"
#include "ui/ui_test_support.h"

using namespace tide;
using test::settle;
using test::tagsOf;
using test::waitUntil;

namespace {

struct Fixture {
    test::StorageFixture storage;
    services::ArticleActions actions{storage.engine(), storage.settings()};
    qint64 feed = test::addFeed(storage, QStringLiteral("News"));
    qint64 article = test::addArticle(storage, feed, {QStringLiteral("one"), 1000});
    qint64 other = test::addArticle(storage, feed, {QStringLiteral("two"), 900});
    QWidget host;
    ui::TagPicker picker{storage.engine(), actions, nullptr, &host};

    Fixture() {
        host.resize(600, 500);
        host.show();
    }

    // False when the popup did not open.
    bool open(qint64 id, const QPoint& anchor = {400, 500}) {
        QSignalSpy opened(&picker, &ui::TagPicker::opened);
        picker.openFor(id, anchor);
        return waitUntil([&] { return opened.count() == 1; }) && picker.isVisible();
    }

    QLineEdit* field() const { return picker.findChild<QLineEdit*>(); }
    QListWidget* list() const { return picker.findChild<QListWidget*>(); }
    void type(const QString& text) {
        field()->clear();
        QTest::keyClicks(field(), text);
    }
    void key(Qt::Key code) { QTest::keyClick(field(), code); }

    // "[x] name" for an attached tag, "[ ] name" for another, the bare text for "Create".
    QStringList rows() const {
        QStringList out;
        for (int i = 0; i < list()->count(); ++i) {
            const QListWidgetItem* item = list()->item(i);
            if (item->data(Qt::CheckStateRole).isValid()) {
                out << (item->checkState() == Qt::Checked ? "[x] " : "[ ] ") + item->text();
            } else {
                out << item->text();
            }
        }
        return out;
    }

    void click(const QString& name) {
        for (int i = 0; i < list()->count(); ++i) {
            if (list()->item(i)->text() != name) continue;
            QTest::mouseClick(list()->viewport(), Qt::LeftButton, Qt::NoModifier,
                              list()->visualItemRect(list()->item(i)).center());
            return;
        }
        FAIL("no row " << name.toStdString());
    }

    int tagCount() { return test::countRows(storage, "SELECT count(*) FROM tag"); }
};

}  // namespace

TEST_CASE("the picker lists the article's own tags first, each group alphabetically", "[tag]") {
    Fixture f;
    test::addTag(f.storage, QStringLiteral("alpha"));
    const qint64 beta = test::addTag(f.storage, QStringLiteral("beta"));
    test::addTag(f.storage, QStringLiteral("gamma"));
    const qint64 delta = test::addTag(f.storage, QStringLiteral("delta"));
    test::attachTag(f.storage, f.article, delta);
    test::attachTag(f.storage, f.article, beta);

    REQUIRE(f.open(f.article));
    CHECK(f.rows() == QStringList{"[x] beta", "[x] delta", "[ ] alpha", "[ ] gamma"});
    CHECK(f.field()->text().isEmpty());
    CHECK(f.list()->currentRow() == 0);
    CHECK(f.picker.focusWidget() == f.field());

    f.picker.hide();
    REQUIRE(f.open(f.other));
    CHECK(f.rows() == QStringList{"[ ] alpha", "[ ] beta", "[ ] delta", "[ ] gamma"});
}

TEST_CASE("clicking a row adds the tag and clicking again removes it", "[tag]") {
    Fixture f;
    test::addTag(f.storage, QStringLiteral("alpha"));
    test::addTag(f.storage, QStringLiteral("beta"));
    REQUIRE(f.open(f.article));

    f.click(QStringLiteral("beta"));
    CHECK(f.picker.isVisible());  // Several tags can be set in one visit.
    CHECK(f.rows() == QStringList{"[ ] alpha", "[x] beta"});
    CHECK(waitUntil([&] { return tagsOf(f.storage, f.article) == QStringList{"beta"}; }));
    f.click(QStringLiteral("alpha"));
    CHECK(waitUntil([&] { return tagsOf(f.storage, f.article) == QStringList{"alpha", "beta"}; }));

    f.click(QStringLiteral("beta"));
    CHECK(f.rows() == QStringList{"[x] alpha", "[ ] beta"});
    CHECK(waitUntil([&] { return tagsOf(f.storage, f.article) == QStringList{"alpha"}; }));
    CHECK(tagsOf(f.storage, f.other).isEmpty());
    CHECK(f.tagCount() == 2);  // Removing from an article keeps the tag.

    f.picker.hide();
    REQUIRE(f.open(f.article));
    CHECK(f.rows() == QStringList{"[x] alpha", "[ ] beta"});
}

TEST_CASE("Return toggles the highlighted tag and arrows move the highlight", "[tag]") {
    Fixture f;
    test::addTag(f.storage, QStringLiteral("alpha"));
    test::addTag(f.storage, QStringLiteral("beta"));
    test::addTag(f.storage, QStringLiteral("gamma"));
    REQUIRE(f.open(f.article));

    f.key(Qt::Key_Up);
    CHECK(f.list()->currentRow() == 0);
    f.key(Qt::Key_Down);
    f.key(Qt::Key_Down);
    f.key(Qt::Key_Down);
    CHECK(f.list()->currentRow() == 2);
    f.key(Qt::Key_Up);
    CHECK(f.list()->currentRow() == 1);

    f.key(Qt::Key_Return);
    CHECK(waitUntil([&] { return tagsOf(f.storage, f.article) == QStringList{"beta"}; }));
    f.key(Qt::Key_Enter);
    CHECK(waitUntil([&] { return tagsOf(f.storage, f.article).isEmpty(); }));
    CHECK(f.picker.isVisible());
}

TEST_CASE("typing filters, and offers to create only a name that does not exist", "[tag]") {
    Fixture f;
    test::addTag(f.storage, QStringLiteral("Research"));
    test::addTag(f.storage, QStringLiteral("Later"));
    REQUIRE(f.open(f.article));

    f.type(QStringLiteral("sear"));
    CHECK(f.rows() == QStringList{"[ ] Research", "Create \"sear\""});
    f.type(QStringLiteral("LATER"));
    CHECK(f.rows() == QStringList{"[ ] Later"});
    f.type(QStringLiteral("  "));
    CHECK(f.rows() == QStringList{"[ ] Later", "[ ] Research"});

    // A tag added while filtered keeps its mark when the filter changes.
    f.type(QStringLiteral("late"));
    f.click(QStringLiteral("Later"));
    f.type({});
    CHECK(f.rows() == QStringList{"[x] Later", "[ ] Research"});
}

TEST_CASE("Return on a new name creates the tag, attaches it and closes", "[tag]") {
    Fixture f;
    REQUIRE(f.open(f.article));
    CHECK(f.rows().isEmpty());
    f.key(Qt::Key_Return);  // Nothing to do, nothing to crash.
    CHECK(f.picker.isVisible());

    f.type(QStringLiteral("  read   soon "));
    CHECK(f.rows() == QStringList{"Create \"read soon\""});
    f.key(Qt::Key_Return);
    CHECK_FALSE(f.picker.isVisible());
    CHECK(waitUntil([&] { return tagsOf(f.storage, f.article) == QStringList{"read soon"}; }));
    CHECK(f.tagCount() == 1);

    REQUIRE(f.open(f.article));
    CHECK(f.field()->text().isEmpty());
    CHECK(f.rows() == QStringList{"[x] read soon"});
}

TEST_CASE("clicking the Create row works too, also below a partial match", "[tag]") {
    Fixture f;
    test::addTag(f.storage, QStringLiteral("Research"));
    REQUIRE(f.open(f.article));
    f.type(QStringLiteral("Res"));
    f.click(QStringLiteral("Create \"Res\""));
    CHECK_FALSE(f.picker.isVisible());
    CHECK(waitUntil([&] { return tagsOf(f.storage, f.article) == QStringList{"Res"}; }));
    CHECK(f.tagCount() == 2);
}

TEST_CASE("a name that differs only in case is the existing tag, in any script", "[tag]") {
    Fixture f;
    test::addTag(f.storage, QString::fromUtf8("Đọc sau"));
    REQUIRE(f.open(f.article));
    f.field()->insert(QString::fromUtf8("đọc SAU"));  // No key codes for these letters.
    CHECK(f.rows() == QStringList{QString::fromUtf8("[ ] Đọc sau")});
    f.key(Qt::Key_Return);
    CHECK(waitUntil(
        [&] { return tagsOf(f.storage, f.article) == QStringList{QString::fromUtf8("Đọc sau")}; }));
    CHECK(f.tagCount() == 1);
}

TEST_CASE("Escape closes the picker and changes nothing", "[tag]") {
    Fixture f;
    test::addTag(f.storage, QStringLiteral("alpha"));
    REQUIRE(f.open(f.article));
    f.type(QStringLiteral("new"));
    f.key(Qt::Key_Escape);
    CHECK_FALSE(f.picker.isVisible());
    settle(f.storage);
    CHECK(tagsOf(f.storage, f.article).isEmpty());
    CHECK(f.tagCount() == 1);
}

TEST_CASE("opening for another article before the first has loaded shows the second", "[tag]") {
    Fixture f;
    const qint64 alpha = test::addTag(f.storage, QStringLiteral("alpha"));
    test::attachTag(f.storage, f.article, alpha);
    QSignalSpy opened(&f.picker, &ui::TagPicker::opened);
    f.picker.openFor(f.article, {400, 500});
    f.picker.openFor(f.other, {400, 500});
    REQUIRE(waitUntil([&] { return opened.count() >= 1; }));
    settle(f.storage);
    CHECK(opened.count() == 1);
    CHECK(f.rows() == QStringList{"[ ] alpha"});
    f.key(Qt::Key_Return);
    CHECK(waitUntil([&] { return tagsOf(f.storage, f.other) == QStringList{"alpha"}; }));
    CHECK(tagsOf(f.storage, f.article) == QStringList{"alpha"});
}

TEST_CASE("the popup opens above its anchor, or below when there is no room", "[tag]") {
    Fixture f;
    const QRect screen = QGuiApplication::primaryScreen()->availableGeometry();
    for (int i = 0; i < 20; ++i) test::addTag(f.storage, QStringLiteral("tag %1").arg(i));

    const QPoint low(screen.center().x(), screen.bottom() - 20);
    REQUIRE(f.open(f.article, low));
    CHECK(f.picker.geometry().bottom() < low.y());
    CHECK(std::abs(f.picker.geometry().center().x() - low.x()) <= 1);
    CHECK(f.picker.height() < 350);  // A long list scrolls instead of filling the screen.
    f.picker.hide();

    const QPoint high(screen.right() - 5, screen.top() + 5);
    REQUIRE(f.open(f.article, high));
    CHECK(f.picker.geometry().top() >= high.y());
    CHECK(f.picker.geometry().right() <= screen.right());
}

TEST_CASE("a screen reader can tell which tags the article has", "[tag][accessibility]") {
    Fixture f;
    const qint64 alpha = test::addTag(f.storage, QStringLiteral("alpha"));
    test::addTag(f.storage, QStringLiteral("beta"));
    test::attachTag(f.storage, f.article, alpha);
    REQUIRE(f.open(f.article));

    const auto spoken = [&](int row) {
        QAccessibleInterface* list = QAccessible::queryAccessibleInterface(f.list());
        return list->child(row)->text(QAccessible::Name);
    };
    CHECK(f.field()->accessibleName() == "Find or create a tag");
    CHECK(spoken(0) == "alpha, added");
    CHECK(spoken(1) == "beta, not added");
    f.click(QStringLiteral("beta"));
    CHECK(spoken(1) == "beta, added");
    f.click(QStringLiteral("alpha"));
    CHECK(spoken(0) == "alpha, not added");
}

// ---- The places that open it

namespace {

ui::AppContext contextFor(Fixture& f) {
    ui::AppContext context;
    context.engine = &f.storage.engine();
    context.settings = &f.storage.settings();
    context.articleActions = &f.actions;
    return context;
}

// The picker a pane created, once it is open.
ui::TagPicker* openedPicker(QWidget& pane) {
    ui::TagPicker* picker = nullptr;
    waitUntil([&] {
        picker = pane.findChild<ui::TagPicker*>();
        return picker != nullptr && picker->isVisible();
    });
    return picker;
}

}  // namespace

TEST_CASE("the reader's tag button tags the open article and the page shows it", "[tag]") {
    Fixture f;
    ui::ReaderPane reader(contextFor(f));
    reader.resize(700, 600);
    reader.show();
    reader.showTagPicker();  // Without an article there is nothing to tag.
    CHECK(reader.findChild<ui::TagPicker*>() == nullptr);

    reader.showArticle(f.article);
    auto* browser = reader.findChild<QTextBrowser*>(QStringLiteral("reader.browser"));
    REQUIRE(browser != nullptr);
    REQUIRE(waitUntil([&] { return browser->toPlainText().contains(QStringLiteral("one")); }));

    reader.showTagPicker();
    ui::TagPicker* picker = openedPicker(reader);
    REQUIRE(picker != nullptr);
    auto* field = picker->findChild<QLineEdit*>();
    QTest::keyClicks(field, QStringLiteral("zebra"));
    QTest::keyClick(field, Qt::Key_Return);
    CHECK(waitUntil([&] { return tagsOf(f.storage, f.article) == QStringList{"zebra"}; }));
    CHECK(waitUntil([&] { return browser->toPlainText().contains(QStringLiteral("zebra")); }));

    reader.showTagPicker();
    REQUIRE(openedPicker(reader) == picker);
    QTest::keyClick(field, Qt::Key_Return);  // Removes it again.
    CHECK(waitUntil([&] { return tagsOf(f.storage, f.article).isEmpty(); }));
    CHECK(waitUntil([&] { return !browser->toPlainText().contains(QStringLiteral("zebra")); }));
}

TEST_CASE("the tag action of a list row tags that row's article", "[tag]") {
    Fixture f;
    ui::ArticlePane pane(contextFor(f));
    pane.resize(320, 600);
    pane.show();
    ui::ArticlePage page;
    page.scope = Scope::all();
    pane.showPage(page);

    auto* view = pane.findChild<ui::ArticleListView*>();
    REQUIRE(view != nullptr);
    auto* model = static_cast<ui::ArticleListModel*>(view->model());
    REQUIRE(waitUntil([&] { return model->rowCount() == 3; }));
    auto* delegate = static_cast<ui::ArticleDelegate*>(view->itemDelegate());
    view->doItemsLayout();
    const int row = model->rowOf(f.other);
    const ui::RowLayout layout =
        delegate->layoutRow(view->visualRect(model->index(row)), *model->articleAt(row));
    QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::NoModifier, layout.actions[2].center());

    ui::TagPicker* picker = openedPicker(pane);
    REQUIRE(picker != nullptr);
    auto* field = picker->findChild<QLineEdit*>();
    QTest::keyClicks(field, QStringLiteral("from the list"));
    QTest::keyClick(field, Qt::Key_Return);
    CHECK(waitUntil([&] { return tagsOf(f.storage, f.other) == QStringList{"from the list"}; }));
    CHECK(tagsOf(f.storage, f.article).isEmpty());
    // The row's tag icon lights up.
    CHECK(waitUntil([&] {
        return model->data(model->index(model->rowOf(f.other)), ui::ArticleListModel::HasTagsRole)
            .toBool();
    }));
}
