// Managing the library from the list the app shows: tags, the folder tree, reordering, dragging,
// copying a feed's address, turning a switched-off feed back on and the post context menu.
#include <catch2/catch_test_macros.hpp>

#include <QCheckBox>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QGuiApplication>
#include <QInputDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMimeData>

#include "services/article_actions.h"
#include "services/library.h"
#include "storage/repositories/tag_repository.h"
#include "ui/app_context.h"
#include "ui/article_pane.h"
#include "ui/list/article_list_model.h"
#include "ui/list/article_list_view.h"
#include "ui/list/tag_drop_shelf.h"
#include "ui/reader/tag_picker.h"
#include "ui/shell/feeds_list_page.h"
#include "ui/sidebar/sidebar_dialogs.h"
#include "ui/ui_test_support.h"
#include "ui/widgets/tab_strip.h"
#include "ui/widgets/toast.h"

using namespace tide;
using test::clickButton;
using test::countRows;
using test::onNextDialog;
using test::settle;
using test::waitUntil;

namespace {

// The roles FeedsListPage stores on its items.
constexpr int kUnreadRole = Qt::UserRole + 4;
constexpr int kDepthRole = Qt::UserRole + 6;
constexpr int kDisabledRole = Qt::UserRole + 7;

// News holds Alpha and, inside it, World holds Beta; Sport is beside News; Loose has no folder.
struct Fixture {
    test::StorageFixture storage;
    services::ArticleActions actions{storage.engine(), storage.settings()};
    services::Library library{storage.engine(), nullptr};
    qint64 news = test::addFolder(storage, QStringLiteral("News"));
    qint64 sport = test::addFolder(storage, QStringLiteral("Sport"));
    qint64 world = test::addFolder(storage, QStringLiteral("World"), news);
    qint64 alpha = test::addFeed(storage, QStringLiteral("Alpha"), news);
    qint64 beta = test::addFeed(storage, QStringLiteral("Beta"), world);
    qint64 loose = test::addFeed(storage, QStringLiteral("Loose"));
    qint64 tag = test::addTag(storage, QStringLiteral("keep"));
    qint64 first = test::addArticle(storage, alpha, {QStringLiteral("first"), 2000});
    qint64 second = test::addArticle(storage, beta, {QStringLiteral("second"), 1000});

    ui::AppContext context() {
        ui::AppContext context;
        context.engine = &storage.engine();
        context.settings = &storage.settings();
        context.articleActions = &actions;
        context.library = &library;
        return context;
    }

    // The parent folder, 0 at the top level.
    qint64 parentOf(qint64 folder) {
        return scalar("SELECT COALESCE(parent_id, 0) FROM folder WHERE id = %1", folder);
    }
    qint64 folderOf(qint64 feed) {
        return scalar("SELECT COALESCE(folder_id, 0) FROM feed WHERE id = %1", feed);
    }
    qint64 folderPosition(qint64 folder) {
        return scalar("SELECT position FROM folder WHERE id = %1", folder);
    }
    qint64 scalar(const char* sql, qint64 id) {
        const QByteArray query = QString::fromLatin1(sql).arg(id).toLatin1();
        return countRows(storage, query.constData());
    }
};

struct Page {
    ui::FeedsListPage page;

    explicit Page(const ui::AppContext& context, bool withFeeds = false) : page(context) {
        page.resize(320, 700);
        page.show();
        page.findChild<ui::TabStrip*>()->setCurrentIndex(1);
        if (withFeeds) showFeeds()->setChecked(true);
    }

    QListWidget* list() const { return page.findChild<QListWidget*>(); }
    QCheckBox* showFeeds() const { return page.findChild<QCheckBox*>(); }
    QStringList names() const {
        QStringList out;
        for (int i = 0; i < list()->count(); ++i) out << list()->item(i)->text();
        return out;
    }
    QListWidgetItem* item(const QString& name) const {
        const auto found = list()->findItems(name, Qt::MatchExactly);
        return found.isEmpty() ? nullptr : found.first();
    }
    bool waitFor(const QString& name) {
        return waitUntil([&] { return item(name) != nullptr; });
    }
    bool waitForNames(const QStringList& expected) {
        return waitUntil([&] { return names() == expected; });
    }
    int depth(const QString& name) const { return item(name)->data(kDepthRole).toInt(); }

    QAction* action(const std::unique_ptr<QMenu>& menu, const char* objectName) const {
        for (QAction* candidate : menu->actions()) {
            if (candidate->objectName() == QLatin1String(objectName)) return candidate;
        }
        return nullptr;
    }
    bool trigger(const QString& row, const char* objectName) {
        const auto menu = page.buildContextMenu(item(row));
        QAction* chosen = action(menu, objectName);
        if (chosen == nullptr || !chosen->isEnabled()) return false;
        chosen->trigger();
        return true;
    }

    // A point of a row: `height` runs from 0 at its top to 1 at its bottom.
    QPoint at(const QString& name, double height = 0.5) const {
        const QRect rect = list()->visualItemRect(item(name));
        return {rect.center().x(), rect.top() + static_cast<int>((rect.height() - 1) * height)};
    }
    // Drags the row `source` to `point` as Qt would deliver it. Says whether the drop was taken.
    bool drag(const QString& source, const QPoint& point) {
        const std::unique_ptr<QMimeData> data(
            list()->model()->mimeData({list()->indexFromItem(item(source))}));
        if (!data) return false;
        const Qt::DropActions actions = Qt::CopyAction | Qt::MoveAction;
        const QPoint where = point;
        QDragEnterEvent enter(where, actions, data.get(), Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(list()->viewport(), &enter);
        QDragMoveEvent move(where, actions, data.get(), Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(list()->viewport(), &move);
        QDropEvent drop(QPointF(where), actions, data.get(), Qt::LeftButton, Qt::NoModifier);
        drop.setAccepted(false);
        QApplication::sendEvent(list()->viewport(), &drop);
        return drop.isAccepted();
    }
};

void switchOff(test::StorageFixture& storage, qint64 feed) {
    storage.run([feed](storage::StorageContext& context) {
        storage::Statement statement(context.db,
                                     "UPDATE feed SET disabled = 1, error_count = 1, "
                                     "last_error = 'HTTP 410 Gone' WHERE id = ?1",
                                     "switch off");
        test::StorageFixture::check(statement.bind(1, feed));
        bool row = false;
        test::StorageFixture::check(statement.step(&row));
        context.deltas.feedsChanged();
        return true;
    });
}

// Chooses the entry reading `label` in the "Move to Folder" dialog; records what it offered.
std::shared_ptr<bool> chooseFolder(const QString& label, QStringList* offered = nullptr) {
    return onNextDialog([label, offered](QWidget* dialog) {
        auto* list = dialog->findChild<QListWidget*>();
        for (int i = 0; i < list->count(); ++i) {
            const QString text = list->item(i)->text().trimmed();
            if (offered != nullptr) offered->append(text);
            if (text == label) list->setCurrentRow(i);
        }
        clickButton(dialog, QStringLiteral("OK"));
    });
}

}  // namespace

TEST_CASE("folders are shown nested, with what is unread below them", "[library_management]") {
    Fixture f;
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("World")));
    CHECK(page.names() == QStringList{"Folders", "News", "World", "Sport", "Tags", "#keep"});
    CHECK(page.depth(QStringLiteral("News")) == 0);
    CHECK(page.depth(QStringLiteral("World")) == 1);
    CHECK(page.depth(QStringLiteral("Sport")) == 0);
    CHECK(page.item(QStringLiteral("News"))->data(kUnreadRole).toInt() == 2);
    CHECK(page.item(QStringLiteral("World"))->data(kUnreadRole).toInt() == 1);
    CHECK(page.item(QStringLiteral("World"))->data(Qt::AccessibleDescriptionRole).toString()
          == "In folder News");

    CHECK(page.showFeeds()->isVisible());
    CHECK(page.showFeeds()->accessibleName() == "Show feeds in folders");
    CHECK((page.showFeeds()->focusPolicy() & Qt::TabFocus) != 0);
    page.showFeeds()->setChecked(true);
    CHECK(page.names()
          == QStringList{"Folders", "News", "World", "Beta", "Alpha", "Sport", "Loose", "Tags",
                         "#keep"});
    CHECK(page.depth(QStringLiteral("Beta")) == 2);
    CHECK(page.depth(QStringLiteral("Alpha")) == 1);
    CHECK(page.depth(QStringLiteral("Loose")) == 0);

    page.page.findChild<ui::TabStrip*>()->setCurrentIndex(0);
    CHECK_FALSE(page.showFeeds()->isVisible());
}

TEST_CASE("New Subfolder creates a folder inside the chosen one", "[library_management]") {
    Fixture f;
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("Sport")));
    const auto seen = onNextDialog([](QWidget* dialog) {
        auto* input = qobject_cast<QInputDialog*>(dialog);
        input->setTextValue(QStringLiteral("Cycling"));
        input->accept();
    });
    REQUIRE(page.trigger(QStringLiteral("Sport"), "folder.newSubfolder"));
    CHECK(*seen);
    REQUIRE(page.waitFor(QStringLiteral("Cycling")));
    CHECK(page.depth(QStringLiteral("Cycling")) == 1);
    CHECK(countRows(f.storage, "SELECT parent_id FROM folder WHERE name = 'Cycling'") == f.sport);
}

TEST_CASE("Move to Folder moves folders and feeds, never a folder into itself",
          "[library_management]") {
    Fixture f;
    Page page(f.context(), true);
    REQUIRE(page.waitFor(QStringLiteral("Loose")));

    QStringList offered;
    auto seen = chooseFolder(QStringLiteral("Sport"), &offered);
    REQUIRE(page.trigger(QStringLiteral("News"), "library.move"));
    CHECK(*seen);
    CHECK(offered == QStringList{"(Top level)", "Sport"});
    REQUIRE(waitUntil([&] { return f.parentOf(f.news) == f.sport; }));
    CHECK(f.parentOf(f.world) == f.news);
    REQUIRE(waitUntil([&] { return page.depth(QStringLiteral("World")) == 2; }));

    offered.clear();
    seen = chooseFolder(QStringLiteral("World"), &offered);
    REQUIRE(page.trigger(QStringLiteral("Loose"), "library.move"));
    CHECK(offered == QStringList{"(No folder)", "Sport", "News", "World"});
    CHECK(waitUntil([&] { return f.folderOf(f.loose) == f.world; }));
}

TEST_CASE("Move Up, Move Down and Option with an arrow reorder", "[library_management]") {
    Fixture f;
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("Sport")));
    {
        const auto menu = page.page.buildContextMenu(page.item(QStringLiteral("News")));
        CHECK_FALSE(page.action(menu, "library.up")->isEnabled());
        CHECK(page.action(menu, "library.down")->isEnabled());
    }
    REQUIRE(page.trigger(QStringLiteral("News"), "library.down"));
    REQUIRE(page.waitForNames({"Folders", "Sport", "News", "World", "Tags", "#keep"}));
    CHECK(f.folderPosition(f.sport) == 0);
    CHECK(f.folderPosition(f.news) == 1);

    page.list()->setCurrentItem(page.item(QStringLiteral("News")));
    QTest::keyClick(page.list(), Qt::Key_Up, Qt::AltModifier);
    CHECK(page.waitForNames({"Folders", "News", "World", "Sport", "Tags", "#keep"}));
    CHECK(f.folderPosition(f.news) == 0);
    CHECK(f.folderPosition(f.sport) == 1);
}

TEST_CASE("folders and feeds can be dragged on the folders tab", "[library_management]") {
    Fixture f;
    Page page(f.context(), true);
    REQUIRE(page.waitFor(QStringLiteral("Loose")));
    CHECK(page.list()->dragEnabled());

    // The middle of a folder takes the dragged row into it.
    CHECK(page.drag(QStringLiteral("Loose"), page.at(QStringLiteral("Sport"))));
    REQUIRE(waitUntil([&] { return f.folderOf(f.loose) == f.sport; }));
    REQUIRE(waitUntil([&] { return page.depth(QStringLiteral("Loose")) == 1; }));

    // Its edge puts a folder beside it.
    CHECK(page.drag(QStringLiteral("Sport"), page.at(QStringLiteral("News"), 0.0)));
    REQUIRE(waitUntil([&] { return f.folderPosition(f.sport) == 0; }));
    CHECK(f.folderPosition(f.news) == 1);
    CHECK(f.parentOf(f.sport) == 0);
    REQUIRE(waitUntil([&] { return page.names().indexOf("Sport") == 1; }));

    // Onto the heading: out to the top level.
    CHECK(page.drag(QStringLiteral("World"), page.at(QStringLiteral("Folders"))));
    REQUIRE(waitUntil([&] { return f.parentOf(f.world) == 0; }));
    REQUIRE(waitUntil([&] { return page.depth(QStringLiteral("World")) == 0; }));

    // Between feeds: into that feed's folder, at that place.
    CHECK(page.drag(QStringLiteral("Beta"), page.at(QStringLiteral("Alpha"), 0.0)));
    REQUIRE(waitUntil([&] { return f.folderOf(f.beta) == f.news; }));
    CHECK(f.scalar("SELECT position FROM feed WHERE id = %1", f.beta) == 0);
    CHECK(f.scalar("SELECT position FROM feed WHERE id = %1", f.alpha) == 1);
}

TEST_CASE("a drop that makes no sense changes nothing", "[library_management]") {
    Fixture f;
    Page page(f.context(), true);
    REQUIRE(page.waitFor(QStringLiteral("Loose")));
    const QStringList before = page.names();

    CHECK_FALSE(page.drag(QStringLiteral("News"), page.at(QStringLiteral("World"))));
    CHECK_FALSE(page.drag(QStringLiteral("News"), page.at(QStringLiteral("News"))));
    CHECK_FALSE(page.drag(QStringLiteral("News"), page.at(QStringLiteral("Alpha"))));
    CHECK_FALSE(page.drag(QStringLiteral("Loose"), page.at(QStringLiteral("#keep"))));
    CHECK_FALSE(page.drag(QStringLiteral("Loose"), page.at(QStringLiteral("Tags"))));
    // Tags are not dragged at all.
    CHECK((page.item(QStringLiteral("#keep"))->flags() & Qt::ItemIsDragEnabled) == 0);
    settle(f.storage);
    CHECK(page.names() == before);
    CHECK(f.parentOf(f.news) == 0);
    CHECK(f.folderOf(f.loose) == 0);

    // My feeds is not a place to arrange folders.
    page.page.findChild<ui::TabStrip*>()->setCurrentIndex(0);
    CHECK_FALSE(page.list()->dragEnabled());
    CHECK_FALSE(page.drag(QStringLiteral("Loose"), page.at(QStringLiteral("Alpha"))));
}

TEST_CASE("a move the library refuses says why", "[library_management]") {
    Fixture f;
    test::addFolder(f.storage, QStringLiteral("World"), f.sport);
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("World")));
    const auto seen = chooseFolder(QStringLiteral("Sport"));
    // The first "World" row is the one inside News.
    REQUIRE(page.trigger(QStringLiteral("World"), "library.move"));
    CHECK(*seen);
    auto* toast = page.page.findChild<ui::Toast*>();
    REQUIRE(toast != nullptr);
    CHECK(waitUntil([&] { return toast->text().contains(QStringLiteral("already a folder")); }));
    CHECK(f.parentOf(f.world) == f.news);
}

TEST_CASE("Copy Feed URL puts the address on the clipboard", "[library_management]") {
    Fixture f;
    Page page(f.context(), true);
    REQUIRE(page.waitFor(QStringLiteral("Alpha")));
    QGuiApplication::clipboard()->clear();
    REQUIRE(page.trigger(QStringLiteral("Alpha"), "feed.copyUrl"));
    CHECK(QGuiApplication::clipboard()->text() == f.storage.feed(f.alpha).url);
}

TEST_CASE("a switched-off feed is marked and can be turned on", "[library_management]") {
    Fixture f;
    Page page(f.context(), true);
    REQUIRE(page.waitFor(QStringLiteral("Alpha")));
    {
        const auto menu = page.page.buildContextMenu(page.item(QStringLiteral("Alpha")));
        CHECK(page.action(menu, "feed.enable") == nullptr);
    }
    switchOff(f.storage, f.alpha);
    REQUIRE(waitUntil([&] {
        const QListWidgetItem* row = page.item(QStringLiteral("Alpha"));
        return row != nullptr && row->data(kDisabledRole).toBool();
    }));
    const QListWidgetItem* row = page.item(QStringLiteral("Alpha"));
    CHECK(row->toolTip().contains(QStringLiteral("HTTP 410")));
    CHECK(row->data(Qt::AccessibleTextRole).toString() == "Alpha, 1 unread, switched off");
    CHECK(row->data(Qt::AccessibleDescriptionRole).toString()
          == "In folder News. Switched off after: HTTP 410 Gone");
    CHECK_FALSE(page.item(QStringLiteral("Beta"))->data(kDisabledRole).toBool());

    REQUIRE(page.trigger(QStringLiteral("Alpha"), "feed.enable"));
    CHECK(waitUntil([&] {
        const QListWidgetItem* item = page.item(QStringLiteral("Alpha"));
        return item != nullptr && !item->data(kDisabledRole).toBool();
    }));
    const Feed feed = f.storage.feed(f.alpha);
    CHECK_FALSE(feed.disabled);
    CHECK(feed.errorCount == 0);
    CHECK(feed.lastError.isEmpty());
}

TEST_CASE("a tag can be renamed and recoloured", "[library_management]") {
    Fixture f;
    test::attachTag(f.storage, f.first, f.tag);
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("#keep")));
    const QImage plain = page.item(QStringLiteral("#keep"))->icon().pixmap(16, 16).toImage();

    const auto seen = onNextDialog([](QWidget* dialog) {
        const auto fields = dialog->findChildren<QLineEdit*>();
        REQUIRE(fields.size() == 2);
        fields.at(0)->setText(QStringLiteral("later"));
        fields.at(1)->setText(QStringLiteral("#ff0000"));
        clickButton(dialog, QStringLiteral("OK"));
    });
    REQUIRE(page.trigger(QStringLiteral("#keep"), "tag.edit"));
    CHECK(*seen);
    REQUIRE(page.waitFor(QStringLiteral("#later")));
    const QImage dot = page.item(QStringLiteral("#later"))->icon().pixmap(16, 16).toImage();
    CHECK(dot != plain);
    CHECK(dot.pixelColor(dot.width() / 2, dot.height() / 2) == QColor(255, 0, 0));
    CHECK(test::tagsOf(f.storage, f.first) == QStringList{"later"});
}

TEST_CASE("deleting a tag says how many posts lose it and asks first", "[library_management]") {
    Fixture f;
    test::attachTag(f.storage, f.first, f.tag);
    test::attachTag(f.storage, f.second, f.tag);
    Page page(f.context());
    REQUIRE(page.waitFor(QStringLiteral("#keep")));
    const auto tags = [&] { return countRows(f.storage, "SELECT count(*) FROM tag"); };

    QString asked;
    auto seen = onNextDialog([&](QWidget* dialog) {
        asked = qobject_cast<QMessageBox*>(dialog)->text();
        clickButton(dialog, QStringLiteral("Cancel"));
    });
    REQUIRE(page.trigger(QStringLiteral("#keep"), "tag.delete"));
    REQUIRE(waitUntil([&] { return *seen; }));
    CHECK(asked.contains(QStringLiteral("\"keep\"")));
    CHECK(asked.contains(QStringLiteral("2 posts will lose it")));
    settle(f.storage);
    CHECK(tags() == 1);

    seen = onNextDialog([](QWidget* dialog) { clickButton(dialog, QStringLiteral("Delete")); });
    REQUIRE(page.trigger(QStringLiteral("#keep"), "tag.delete"));
    REQUIRE(waitUntil([&] { return *seen; }));
    CHECK(waitUntil([&] { return tags() == 0; }));
    CHECK(countRows(f.storage, "SELECT count(*) FROM article") == 2);
    CHECK(waitUntil([&] { return page.item(QStringLiteral("#keep")) == nullptr; }));
}

TEST_CASE("the delete-tag warning counts one post as one", "[library_management]") {
    CHECK(ui::formatDeleteTagMessage(QStringLiteral("x"), 1)
              .contains(QStringLiteral("1 post will lose it.")));
    CHECK(ui::formatDeleteTagMessage(QStringLiteral("x"), 0)
              .contains(QStringLiteral("0 posts will lose it.")));
}

TEST_CASE("a post's context menu opens its tags", "[library_management]") {
    Fixture f;
    ui::ArticlePane pane(f.context());
    pane.resize(360, 600);
    pane.show();
    ui::ArticlePage all;
    all.scope = Scope::all();
    pane.showPage(all);
    auto* view = pane.findChild<ui::ArticleListView*>();
    REQUIRE(view != nullptr);
    // Row 0 is the day heading.
    REQUIRE(waitUntil([&] { return view->model()->rowCount() >= 2; }));
    const QPoint at = view->visualRect(view->model()->index(1, 0)).center();

    QStringList offered;
    QTimer::singleShot(0, qApp, [&] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (menu == nullptr) return;
        QAction* tags = nullptr;
        for (QAction* action : menu->actions()) {
            offered << action->text();
            if (action->objectName() == QLatin1String("article.tags")) tags = action;
        }
        menu->close();
        if (tags != nullptr) tags->trigger();
    });
    QContextMenuEvent event(QContextMenuEvent::Mouse, at, view->viewport()->mapToGlobal(at));
    QApplication::sendEvent(view->viewport(), &event);
    CHECK(offered == QStringList{"Tags..."});
    CHECK(waitUntil([&] {
        const auto* picker = pane.findChild<ui::TagPicker*>();
        return picker != nullptr && picker->isVisible();
    }));
}

TEST_CASE("a post dragged onto a tag is tagged with it", "[library_management]") {
    Fixture f;
    ui::ArticlePane pane(f.context());
    pane.resize(360, 600);
    pane.show();
    ui::ArticlePage all;
    all.scope = Scope::all();
    pane.showPage(all);
    auto* view = pane.findChild<ui::ArticleListView*>();
    auto* shelf = pane.findChild<ui::TagDropShelf*>();
    REQUIRE(view != nullptr);
    REQUIRE(shelf != nullptr);
    REQUIRE(waitUntil([&] { return view->model()->rowCount() >= 2 && shelf->count() == 1; }));
    CHECK_FALSE(shelf->isVisible());

    emit view->dragStarted();
    REQUIRE(shelf->isVisible());
    const QModelIndex post = view->model()->index(1, 0);  // Row 0 is the day heading.
    const std::unique_ptr<QMimeData> dragged(view->model()->mimeData({post}));
    const QPoint onTag = shelf->visualItemRect(shelf->item(0)).center();
    QDragEnterEvent enter(onTag, Qt::CopyAction, dragged.get(), Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(shelf->viewport(), &enter);
    QDragMoveEvent move(onTag, Qt::CopyAction, dragged.get(), Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(shelf->viewport(), &move);
    CHECK(move.isAccepted());
    QDropEvent drop(QPointF(onTag), Qt::CopyAction, dragged.get(), Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(shelf->viewport(), &drop);
    CHECK(drop.isAccepted());
    emit view->dragEnded();
    CHECK_FALSE(shelf->isVisible());

    const qint64 articleId = post.data(ui::ArticleListModel::ArticleIdRole).toLongLong();
    REQUIRE(waitUntil([&] {
        return f.storage.run([&](storage::StorageContext& context) {
            QVector<Tag> attached;
            storage::TagRepository(context.db).tagsForArticle(articleId, &attached);
            return attached.size() == 1 && attached.first().id == f.tag;
        });
    }));
}

