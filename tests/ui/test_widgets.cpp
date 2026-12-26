// The shared small widgets: icons, tabs, search field, state view and toast.
#include <catch2/catch_test_macros.hpp>

#include <QAccessible>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QVBoxLayout>

#include "services/settings_store.h"
#include "support/storage_fixture.h"
#include "support/ui_shot.h"
#include "ui/theme.h"
#include "ui/widgets/accessibility.h"
#include "ui/widgets/app_style.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/icon.h"
#include "ui/widgets/search_field.h"
#include "ui/widgets/state_view.h"
#include "ui/widgets/tab_strip.h"
#include "ui/widgets/toast.h"

using namespace tide;

TEST_CASE("every icon draws something in the requested colour", "[ui_widgets]") {
    for (int i = 0; i <= static_cast<int>(ui::Icon::Last); ++i) {
        const QImage image =
                ui::iconPixmap(static_cast<ui::Icon>(i), 24, QColor(255, 0, 0), 1.0).toImage();
        int painted = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                const QColor color = image.pixelColor(x, y);
                if (color.alpha() < 128) continue;
                ++painted;
                REQUIRE(color.green() == 0);
            }
        }
        INFO("icon " << i);
        CHECK(painted > 20);
        CHECK(painted < 24 * 24 * 3 / 4);
    }
}

TEST_CASE("tabs switch by click, key and call, and report each change once", "[ui_widgets]") {
    ui::TabStrip tabs(nullptr);
    tabs.addTab(QStringLiteral("All posts"));
    tabs.addTab(QStringLiteral("Unread"));
    tabs.addTab(QStringLiteral("Starred"));
    tabs.show();
    QSignalSpy changed(&tabs, &ui::TabStrip::currentChanged);

    CHECK(tabs.currentIndex() == 0);
    tabs.setCurrentIndex(0);
    CHECK(changed.isEmpty());
    const auto buttons = tabs.findChildren<QAbstractButton*>();
    REQUIRE(buttons.size() == 3);
    QTest::mouseClick(buttons[2], Qt::LeftButton);
    CHECK(tabs.currentIndex() == 2);
    QTest::keyClick(buttons[2], Qt::Key_Left);
    CHECK(tabs.currentIndex() == 1);
    CHECK(changed.count() == 2);
    tabs.setCurrentIndex(9);
    CHECK(tabs.currentIndex() == 1);
    tabs.setTabText(1, QStringLiteral("Unread (4)"));
    CHECK(tabs.tabText(1) == QStringLiteral("Unread (4)"));
}

TEST_CASE("a screen reader press on a checkable button acts like a click", "[ui_widgets]") {
    ui::installAccessibility();
    ui::TabStrip tabs(nullptr);
    tabs.addTab(QStringLiteral("All posts"));
    tabs.addTab(QStringLiteral("Starred"));
    tabs.show();
    QSignalSpy changed(&tabs, &ui::TabStrip::currentChanged);
    const auto buttons = tabs.findChildren<QAbstractButton*>();
    REQUIRE(buttons.size() == 2);

    QAccessibleInterface* iface = QAccessible::queryAccessibleInterface(buttons[1]);
    REQUIRE(iface != nullptr);
    REQUIRE(iface->actionInterface() != nullptr);
    CHECK(iface->text(QAccessible::Name) == QStringLiteral("Starred"));
    CHECK(iface->state().checkable);
    CHECK_FALSE(iface->state().checked);
    CHECK(iface->actionInterface()->actionNames().contains(
        QAccessibleActionInterface::toggleAction()));

    iface->actionInterface()->doAction(QAccessibleActionInterface::toggleAction());

    CHECK(tabs.currentIndex() == 1);
    CHECK(changed.count() == 1);
    CHECK(iface->state().checked);

    QPushButton box;
    box.setCheckable(true);
    QSignalSpy clicked(&box, &QPushButton::clicked);
    QAccessibleInterface* boxIface = QAccessible::queryAccessibleInterface(&box);
    REQUIRE(boxIface != nullptr);
    CHECK(boxIface->role() == QAccessible::CheckBox);
    boxIface->actionInterface()->doAction(QAccessibleActionInterface::toggleAction());
    CHECK(clicked.count() == 1);
    CHECK(box.isChecked());
}

TEST_CASE("the search field waits for a pause and clears with Escape", "[ui_widgets]") {
    ui::SearchField field(QStringLiteral("Search"), nullptr);
    QSignalSpy searched(&field, &ui::SearchField::searchChanged);
    QSignalSpy escaped(&field, &ui::SearchField::escaped);

    QTest::keyClicks(&field, QStringLiteral("rust "));
    CHECK(searched.isEmpty());
    REQUIRE(searched.wait(2000));
    CHECK(searched.takeFirst().at(0).toString() == QStringLiteral("rust"));

    QTest::keyClick(&field, Qt::Key_Return);
    CHECK(searched.isEmpty());
    QTest::keyClick(&field, Qt::Key_Escape);
    REQUIRE(searched.count() == 1);
    CHECK(searched.at(0).at(0).toString().isEmpty());
    CHECK(escaped.isEmpty());
    QTest::keyClick(&field, Qt::Key_Escape);
    CHECK(escaped.count() == 1);
}

TEST_CASE("a toast expires, reports its action once and gives way to the next", "[ui_widgets]") {
    QWidget host;
    host.resize(400, 300);
    host.show();
    ui::Toast toast(nullptr, &host);
    QSignalSpy expired(&toast, &ui::Toast::expired);
    QSignalSpy acted(&toast, &ui::Toast::actionTriggered);

    toast.showMessage(QStringLiteral("First"), QStringLiteral("Undo"), 10'000, true);
    CHECK(host.rect().contains(toast.geometry()));
    CHECK(toast.findChild<QPushButton*>()->text() == QStringLiteral("Undo (10)"));
    toast.showMessage(QStringLiteral("Second"), QStringLiteral("Undo"), 10'000);
    CHECK(expired.count() == 1);
    QTest::mouseClick(toast.findChild<QPushButton*>(), Qt::LeftButton);
    CHECK(acted.count() == 1);
    CHECK(expired.count() == 1);
    CHECK_FALSE(toast.isVisible());

    toast.showMessage(QStringLiteral("Third"), {}, 50);
    CHECK(expired.wait(2000));
    CHECK_FALSE(toast.isVisible());
}

TEST_CASE("the state view shows an action only when it has one", "[ui_widgets]") {
    ui::StateView view(nullptr);
    view.setState(ui::StateView::State::Empty, QStringLiteral("No feeds yet"), {},
                  QStringLiteral("Add a feed"));
    view.show();
    QSignalSpy acted(&view, &ui::StateView::actionTriggered);
    const auto buttons = view.findChildren<QPushButton*>();
    REQUIRE(buttons.size() == 2);
    CHECK(buttons[0]->isVisible());
    CHECK_FALSE(buttons[1]->isVisible());
    buttons[0]->click();
    CHECK(acted.count() == 1);
    CHECK(view.accessibleName() == QStringLiteral("No feeds yet"));
    view.setState(ui::StateView::State::Loading, QStringLiteral("Loading"));
    CHECK_FALSE(buttons[0]->isVisible());
}

TEST_CASE("widget gallery", "[ui_widgets]") {
    test::StorageFixture storage;
    ui::ThemeManager themes(storage.settings());
    ui::followAppStyle(themes);
    for (const QString& name : {QStringLiteral("light"), QStringLiteral("dark")}) {
        REQUIRE(storage.settings().set(QStringLiteral("reading.theme"), name));
        QWidget gallery;
        auto* layout = new QVBoxLayout(&gallery);
        auto* grid = new QGridLayout;
        for (int i = 0; i <= static_cast<int>(ui::Icon::Last); ++i) {
            auto* label = new QLabel;
            label->setPixmap(ui::iconPixmap(static_cast<ui::Icon>(i), 28, themes.current().text));
            grid->addWidget(label, i / 13, i % 13);
        }
        layout->addLayout(grid);
        auto* tabs = new ui::TabStrip(&themes);
        tabs->addTab(QStringLiteral("All posts"));
        tabs->addTab(QStringLiteral("Unread (42)"));
        tabs->addTab(QStringLiteral("Starred"));
        layout->addWidget(tabs);
        layout->addWidget(new ui::SearchField(QStringLiteral("Search posts"), &themes));
        auto* state = new ui::StateView(&themes);
        state->setState(ui::StateView::State::Error, QStringLiteral("Could not load posts"),
                        QStringLiteral("The database is busy."), QStringLiteral("Try again"),
                        QStringLiteral("Details"));
        layout->addWidget(state);
        layout->addWidget(new ui::RoundButton(ui::Icon::Check, QStringLiteral("Mark all read"),
                                              &themes));
        gallery.resize(520, 620);
        gallery.show();
        ui::Toast toast(&themes, &gallery);
        toast.showMessage(QStringLiteral("Marked 42 articles read"), QStringLiteral("Undo"),
                          10'000, true);
        QCoreApplication::processEvents();
        test::saveShot(gallery, QStringLiteral("widgets-") + name);
        CHECK(gallery.palette().color(QPalette::WindowText) == themes.current().text);
    }
}
