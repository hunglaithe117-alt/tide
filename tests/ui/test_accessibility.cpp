// T8.3: what VoiceOver is told. Every control of the window, the panes, settings and the dialogs
// has a spoken name, list rows have text, and a screen reader's press works like a click.
#include <catch2/catch_test_macros.hpp>

#include <QAbstractItemView>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QAccessible>
#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QDateTime>
#include <QHeaderView>
#include <QKeySequenceEdit>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSignalSpy>
#include <QStackedWidget>
#include <QTest>
#include <QTextEdit>

#include <set>

#include "core/discovery_links.h"
#include "net/http_fetcher.h"
#include "platform/interfaces/keychain_bridge.h"
#include "platform/interfaces/speech_bridge.h"
#include "services/ai_service.h"
#include "services/article_actions.h"
#include "services/feed_finder.h"
#include "services/library.h"
#include "services/opml_service.h"
#include "services/outbox_worker.h"
#include "services/publish_service.h"
#include "services/sources/source_registry.h"
#include "services/sync_service.h"
#include "services/tts_controller.h"
#include "storage/repositories/dashboard_repository.h"
#include "storage/repositories/saved_search_repository.h"
#include "ui/app_context.h"
#include "ui/article_pane.h"
#include "ui/dialogs/add_feed_dialog.h"
#include "ui/dialogs/feed_diagnostics_dialog.h"
#include "ui/dialogs/feed_settings_dialog.h"
#include "ui/dialogs/import_report_dialog.h"
#include "ui/dialogs/licenses_dialog.h"
#include "ui/list/article_list_model.h"
#include "ui/list/article_list_view.h"
#include "ui/reader/tag_picker.h"
#include "ui/reader_pane.h"
#include "ui/rules/hidden_articles_drawer.h"
#include "ui/rules/rules_editor.h"
#include "ui/rules/rules_window.h"
#include "ui/settings/settings_page.h"
#include "ui/shell/icon_rail.h"
#include "ui/shell/main_window.h"
#include "ui/sidebar/sidebar_dialogs.h"
#include "ui/theme.h"
#include "ui/ui_test_support.h"
#include "ui/views/briefing_view.h"
#include "ui/views/dashboard_card_dialog.h"
#include "ui/views/dashboard_view.h"
#include "ui/widgets/accessibility.h"

using namespace tide;
using test::settle;
using test::waitUntil;

namespace {

class MemoryKeychain final : public platform::IKeychainBridge {
public:
    bool setSecret(const QString& key, const QString& value, QString*) override {
        secrets_.insert(key, value);
        return true;
    }
    std::optional<QString> getSecret(const QString& key, QString*) const override {
        return secrets_.contains(key) ? std::optional<QString>(secrets_.value(key)) : std::nullopt;
    }
    bool deleteSecret(const QString& key, QString*) override {
        secrets_.remove(key);
        return true;
    }

private:
    QHash<QString, QString> secrets_;
};

class SilentSpeech final : public platform::ISpeechBridge {
public:
    QVector<platform::SpeechVoice> availableVoices() const override { return {}; }
    void speak(const QString&, const QString&, float) override {
        state_ = platform::SpeechState::Speaking;
        emit stateChanged(state_);
    }
    void pause() override {}
    void resume() override {}
    void stop() override {
        state_ = platform::SpeechState::Stopped;
        emit stateChanged(state_);
    }
    platform::SpeechState state() const override { return state_; }

private:
    platform::SpeechState state_ = platform::SpeechState::Stopped;
};

// Every service the UI can use, over one database with a little of everything in it. Nothing here
// touches the network unless a button that fetches is pressed.
struct World {
    test::StorageFixture storage;
    net::HttpFetcher fetcher;
    MemoryKeychain keychain;
    SilentSpeech speech;
    core::DiscoveryLinkExtractor links;
    services::FeedFinder finder{fetcher, links};
    services::SourceRegistry sources{fetcher, &keychain};
    services::ArticleActions actions{storage.engine(), storage.settings()};
    services::Library library{storage.engine(), nullptr};
    services::OpmlService opml{storage.engine()};
    services::OutboxWorker outbox{storage.engine(), fetcher, storage.settings(), &keychain};
    services::PublishService publish{storage.engine()};
    services::SyncService sync{storage.engine(), fetcher, storage.settings(), &keychain};
    services::AiService ai{storage.engine(), fetcher, storage.settings(), keychain};
    services::TtsController tts{speech, storage.settings()};
    ui::ThemeManager theme{storage.settings()};
    qint64 folder = 0;
    qint64 feed = 0;
    qint64 article = 0;
    qint64 hiddenArticle = 0;

    World() {
        ui::installAccessibility();
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        folder = test::addFolder(storage, QStringLiteral("Tech"));
        feed = test::addFeed(storage, QStringLiteral("Daily"), folder);
        article = test::addArticle(storage, feed, {QStringLiteral("Welcome"), now - 60});
        test::ArticleSeed hidden;
        hidden.title = QStringLiteral("Hidden post");
        hidden.publishedAt = now - 120;
        hidden.hidden = true;
        hiddenArticle = test::addArticle(storage, feed, hidden);
        test::attachTag(storage, article, test::addTag(storage, QStringLiteral("keep")));
        storage.settings().set(QStringLiteral("ai.enabled"), true);
    }

    ui::AppContext context() {
        ui::AppContext context;
        context.engine = &storage.engine();
        context.settings = &storage.settings();
        context.fetcher = &fetcher;
        context.feedFinder = &finder;
        context.sources = &sources;
        context.articleActions = &actions;
        context.library = &library;
        context.opml = &opml;
        context.outbox = &outbox;
        context.publish = &publish;
        context.sync = &sync;
        context.ai = &ai;
        context.tts = &tts;
        context.keychain = &keychain;
        context.theme = &theme;
        return context;
    }
};

bool isControl(const QWidget* widget) {
    const QWidget* parent = widget->parentWidget();
    // Qt's own button for menu entries that do not fit.
    if (widget->objectName() == QStringLiteral("qt_menubar_ext_button")) return false;
    // The parts a compound control is made of are spoken as the whole.
    if (qobject_cast<const QAbstractSpinBox*>(parent) != nullptr
        || qobject_cast<const QComboBox*>(parent) != nullptr
        || qobject_cast<const QKeySequenceEdit*>(parent) != nullptr) {
        return false;
    }
    if (widget->inherits("QComboBoxListView") || widget->inherits("QHeaderView")
        || widget->inherits("QTableCornerButton") || widget->inherits("QLineEditIconButton")
        || qobject_cast<const QScrollBar*>(widget) != nullptr) {
        return false;
    }
    // A button without a label that is deliberately not shown, such as an unused state action.
    if (const auto* button = qobject_cast<const QPushButton*>(widget)) {
        if (button->text().isEmpty() && widget->testAttribute(Qt::WA_WState_ExplicitShowHide)
            && widget->isHidden()) {
            return false;
        }
    }
    return qobject_cast<const QAbstractButton*>(widget) != nullptr
        || qobject_cast<const QLineEdit*>(widget) != nullptr
        || qobject_cast<const QComboBox*>(widget) != nullptr
        || qobject_cast<const QAbstractSpinBox*>(widget) != nullptr
        || qobject_cast<const QTextEdit*>(widget) != nullptr
        || qobject_cast<const QPlainTextEdit*>(widget) != nullptr
        || qobject_cast<const QAbstractItemView*>(widget) != nullptr
        || qobject_cast<const QKeySequenceEdit*>(widget) != nullptr
        || qobject_cast<const QAbstractSlider*>(widget) != nullptr;
}

QString spokenName(QWidget* widget) {
    QAccessibleInterface* iface = QAccessible::queryAccessibleInterface(widget);
    return iface != nullptr ? iface->text(QAccessible::Name) : QString();
}

// The controls under `root` that VoiceOver would read as nothing, or as a bare symbol.
QStringList unnamed(QWidget* root, int* checked = nullptr) {
    static const QRegularExpression word(QStringLiteral("\\p{L}{2}"));
    QStringList out;
    QList<QWidget*> widgets = root->findChildren<QWidget*>();
    widgets.prepend(root);
    for (QWidget* widget : widgets) {
        if (!isControl(widget)) continue;
        // An action button that has nothing to do is left blank and out of sight.
        const auto* push = qobject_cast<const QPushButton*>(widget);
        if (push != nullptr && push->text().isEmpty() && !widget->isVisibleTo(root)) continue;
        if (checked != nullptr) ++*checked;
        const QString name = spokenName(widget);
        // A combo box named after its value says "15 px" and not what that is.
        const auto* combo = qobject_cast<const QComboBox*>(widget);
        const bool labelled = combo == nullptr || name != combo->currentText();
        if (name.contains(word) && labelled) continue;
        const auto* button = qobject_cast<const QAbstractButton*>(widget);
        const QWidget* parent = widget->parentWidget();
        out << QStringLiteral("%1 '%2' text '%3' name '%4' label '%5' in %6")
                   .arg(QString::fromLatin1(widget->metaObject()->className()),
                        widget->objectName(), button ? button->text() : QString(), name,
                        widget->accessibleName(),
                        QString::fromLatin1(parent ? parent->metaObject()->className() : ""));
    }
    out.removeDuplicates();
    return out;
}

std::string listing(const QStringList& lines) { return lines.join('\n').toStdString(); }

#define CHECK_ALL_NAMED(root, atLeast)                 \
    do {                                               \
        int controls = 0;                              \
        const QStringList missing = unnamed(root, &controls); \
        INFO(listing(missing));                        \
        CHECK(missing.isEmpty());                      \
        CHECK(controls >= (atLeast));                  \
    } while (false)

const QStringList kSections{"home",  "shortcuts", "data",      "integrations", "publishing",
                            "ai",    "sync",      "assistant", "about"};

}  // namespace

// ---- Names

TEST_CASE("the main window's controls all have spoken names", "[accessibility]") {
    World world;
    ui::MainWindow window(world.context());
    window.show();
    window.readerPane()->showArticle(world.article);
    window.readerPane()->toggleListen();
    for (const ui::RailTab tab : {ui::RailTab::Home, ui::RailTab::Feeds, ui::RailTab::Discover,
                                  ui::RailTab::Settings}) {
        window.switchTab(tab);
    }
    settle(world.storage);
    window.readerPane()->toggleNotes();
    CHECK_ALL_NAMED(&window, 40);
}

TEST_CASE("every settings page's controls have spoken names", "[accessibility]") {
    World world;
    ui::SettingsPage settings(world.context());
    settings.resize(500, 700);
    settings.show();
    for (const QString& section : kSections) {
        settings.openSection(section);
        REQUIRE(settings.currentSection() == section);
    }
    settle(world.storage);
    CHECK_ALL_NAMED(&settings, 60);
}

TEST_CASE("the feed dialogs' controls have spoken names", "[accessibility]") {
    World world;

    ui::AddFeedDialog add(world.context());
    add.show();
    auto* adapters = add.findChild<QComboBox*>(QStringLiteral("add_feed.adapter"));
    REQUIRE(adapters != nullptr);
    REQUIRE(adapters->count() > 3);
    for (int tab = 0; tab < 3; ++tab) add.setActiveTab(tab);
    for (int i = 0; i < adapters->count(); ++i) {
        adapters->setCurrentIndex(i);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        INFO("adapter " << adapters->itemText(i).toStdString());
        CHECK_ALL_NAMED(&add, 8);
    }

    ui::FeedSettingsDialog settings(world.feed, world.context());
    settings.show();
    settle(world.storage);
    CHECK_ALL_NAMED(&settings, 10);

    ui::FeedDiagnosticsDialog diagnostics(world.feed, world.context());
    diagnostics.show();
    settle(world.storage);
    CHECK_ALL_NAMED(&diagnostics, 4);

    services::ImportReport report;
    report.importedCount = 1;
    report.skippedDuplicateCount = 1;
    report.skippedDuplicates.append({QStringLiteral("Twice"), QStringLiteral("https://a.example")});
    services::OpmlFailure failure;
    failure.title = QStringLiteral("Bad");
    failure.url = QStringLiteral("ftp://b.example");
    failure.reason = QStringLiteral("Unsupported address");
    report.failedItems.append(failure);
    ui::ImportReportDialog import(report);
    import.show();
    CHECK_ALL_NAMED(&import, 4);

    ui::LicensesDialog licenses(&world.theme);
    licenses.show();
    CHECK_ALL_NAMED(&licenses, 3);
}

TEST_CASE("the folder, tag, search and tag picker popups have spoken names", "[accessibility]") {
    World world;
    ui::TagEditDialog tag(QStringLiteral("keep"), QStringLiteral("#336699"));
    tag.show();
    CHECK_ALL_NAMED(&tag, 4);

    storage::SavedSearch search;
    search.name = QStringLiteral("Rust");
    search.query = QStringLiteral("rust");
    ui::SavedSearchEditDialog saved(search);
    saved.show();
    CHECK_ALL_NAMED(&saved, 4);

    ui::MoveToFolderDialog move({{std::nullopt, QStringLiteral("(Root)")},
                                 {world.folder, QStringLiteral("Tech")}},
                                std::nullopt);
    move.show();
    CHECK_ALL_NAMED(&move, 3);

    QWidget host;
    host.show();
    ui::TagPicker picker(world.storage.engine(), world.actions, &world.theme, &host);
    picker.openFor(world.article, {400, 500});
    REQUIRE(waitUntil([&] { return picker.isVisible(); }));
    CHECK_ALL_NAMED(&picker, 2);
}

TEST_CASE("the rules screens' controls have spoken names", "[accessibility]") {
    World world;

    ui::RulesEditor editor(world.context());
    editor.show();
    settle(world.storage);
    ui::RuleDraft draft;
    draft.name = QStringLiteral("Mute");
    draft.scope = core::RuleScope::Folder;
    draft.scopeId = world.folder;
    draft.match = ui::DraftNode::group(
        ui::DraftNode::Kind::All,
        {ui::DraftNode::condition(QStringLiteral("title"), QStringLiteral("contains"),
                                  QStringLiteral("ads")),
         ui::DraftNode::condition(QStringLiteral("word_count"), QStringLiteral("gt"),
                                  QStringLiteral("100")),
         ui::DraftNode::group(
             ui::DraftNode::Kind::Any,
             {ui::DraftNode::condition(QStringLiteral("has_enclosure"), QStringLiteral("equals"),
                                       QStringLiteral("true"))})});
    draft.actions = {ui::DraftAction{QStringLiteral("add_tag"), QStringLiteral("noise")}};
    editor.setCurrentDraft(draft);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    editor.setShowHiddenDrawer(true);
    settle(world.storage);
    CHECK_ALL_NAMED(&editor, 30);

    ui::RulesWindow window(world.context());
    window.show();
    settle(world.storage);
    CHECK_ALL_NAMED(&window, 10);

    ui::HiddenArticlesDrawer drawer(world.context());
    drawer.show();
    drawer.reload();
    settle(world.storage);
    CHECK_ALL_NAMED(&drawer, 4);
}

TEST_CASE("the briefing and dashboard controls have spoken names", "[accessibility]") {
    World world;

    ui::BriefingView briefing(world.context());
    briefing.resize(700, 600);
    briefing.show();
    briefing.reload();
    REQUIRE(waitUntil([&] { return !briefing.findChildren<QPushButton*>(
                                               QRegularExpression("briefing.mark_read.*"))
                                       .isEmpty(); }));
    CHECK_ALL_NAMED(&briefing, 6);

    world.storage.run([&](storage::StorageContext& context) {
        storage::DashboardWidget widget;
        widget.kind = storage::DashboardWidgetKind::Feed;
        widget.configJson = QStringLiteral("{\"id\": %1}").arg(world.feed);
        qint64 id = 0;
        test::StorageFixture::check(
            storage::DashboardRepository(context.db).insert(widget, &id));
        widget.configJson = QStringLiteral("{\"id\": 999999}");  // No such source.
        widget.position = 1;
        test::StorageFixture::check(
            storage::DashboardRepository(context.db).insert(widget, &id));
        return true;
    });
    ui::DashboardView dashboard(world.context());
    dashboard.resize(900, 600);
    dashboard.show();
    dashboard.reload();
    settle(world.storage);
    INFO("cards " << dashboard.findChildren<ui::DashboardCardWidget*>().size());
    REQUIRE(waitUntil(
        [&] { return dashboard.findChildren<ui::DashboardCardWidget*>().size() >= 2; }));
    CHECK_ALL_NAMED(&dashboard, 10);

    ui::DashboardCardDialog card(services::DashboardSources{}, &world.theme);
    card.show();
    CHECK_ALL_NAMED(&card, 6);
}

TEST_CASE("a drop-down is announced by its label, with the choice as its value",
          "[accessibility]") {
    ui::installAccessibility();
    QComboBox combo;
    combo.addItems({QStringLiteral("10 px"), QStringLiteral("15 px")});
    combo.setCurrentIndex(1);
    combo.setAccessibleName(QStringLiteral("Text size"));
    combo.show();
    QAccessibleInterface* iface = QAccessible::queryAccessibleInterface(&combo);
    REQUIRE(iface != nullptr);
    CHECK(iface->role() == QAccessible::ComboBox);
    CHECK(iface->text(QAccessible::Name) == "Text size");
    CHECK(iface->text(QAccessible::Value) == "15 px");
    REQUIRE(iface->childCount() == 1);
    CHECK(iface->indexOfChild(iface->child(0)) == 0);
    CHECK(iface->state().collapsed);

    REQUIRE(iface->actionInterface() != nullptr);
    CHECK(iface->actionInterface()->actionNames().contains(
        QAccessibleActionInterface::pressAction()));
    iface->actionInterface()->doAction(QAccessibleActionInterface::pressAction());
    CHECK(iface->state().expanded);
    iface->actionInterface()->doAction(QAccessibleActionInterface::showMenuAction());
    CHECK(iface->state().collapsed);

    // A form row's label names it when nothing else does.
    QWidget form;
    auto* layout = new QFormLayout(&form);
    auto* plain = new QComboBox;
    plain->addItem(QStringLiteral("Tech"));
    layout->addRow(QStringLiteral("Folder:"), plain);
    form.show();
    CHECK(spokenName(plain) == "Folder:");
}

// ---- Rows

TEST_CASE("article rows are read with their state, title, feed and date", "[accessibility]") {
    World world;
    ui::ArticlePane pane(world.context());
    pane.resize(320, 600);
    pane.show();
    ui::ArticlePage page;
    page.scope = Scope::all();
    pane.showPage(page);
    auto* view = pane.findChild<ui::ArticleListView*>();
    auto* model = static_cast<ui::ArticleListModel*>(view->model());
    REQUIRE(waitUntil([&] { return model->rowCount() == 2; }));

    CHECK(spokenName(view) == "Articles");
    QAccessibleInterface* list = QAccessible::queryAccessibleInterface(view);
    REQUIRE(list != nullptr);
    REQUIRE(list->childCount() >= 2);
    CHECK(list->child(0)->text(QAccessible::Name) == "Today");
    QString row = list->child(1)->text(QAccessible::Name);
    CHECK(row.startsWith("Unread, Welcome, Daily, "));

    world.actions.setStarred(world.article, true);
    world.actions.markRead({world.article});
    CHECK(waitUntil([&] {
        return list->child(1)->text(QAccessible::Name).startsWith("Read, starred, Welcome, ");
    }));
}

TEST_CASE("list rows in the dialogs have text", "[accessibility]") {
    World world;
    ui::HiddenArticlesDrawer drawer(world.context());
    drawer.show();
    drawer.reload();
    auto* list = drawer.findChild<QListWidget*>();
    REQUIRE(list != nullptr);
    REQUIRE(waitUntil([&] { return list->count() == 1; }));
    QAccessibleInterface* iface = QAccessible::queryAccessibleInterface(list);
    CHECK(iface->child(0)->text(QAccessible::Name).contains("Hidden post"));
}

// ---- Press

TEST_CASE("a screen reader press works on every checkable control", "[accessibility]") {
    World world;
    ui::MainWindow window(world.context());
    window.show();
    window.readerPane()->showArticle(world.article);
    ui::SettingsPage* settings = window.settingsPage();
    window.switchTab(ui::RailTab::Settings);
    for (const QString& section : kSections) settings->openSection(section);
    settings->openSection(QStringLiteral("home"));
    settle(world.storage);

    const auto press = [](QAbstractButton* button) {
        QAccessibleInterface* iface = QAccessible::queryAccessibleInterface(button);
        REQUIRE(iface != nullptr);
        REQUIRE(iface->actionInterface() != nullptr);
        CHECK(iface->state().checkable);
        CHECK(bool(iface->state().checked) == button->isChecked());
        CHECK(iface->actionInterface()->actionNames().contains(
            QAccessibleActionInterface::toggleAction()));
        iface->actionInterface()->doAction(QAccessibleActionInterface::pressAction());
    };

    std::set<QString> pressed;
    const auto buttons = window.findChildren<QAbstractButton*>();
    QVector<QPointer<QAbstractButton>> checkable;
    for (QAbstractButton* button : buttons) {
        if (button->isCheckable()) checkable.append(button);
    }
    for (const QPointer<QAbstractButton>& button : std::as_const(checkable)) {
        if (button.isNull() || !button->isEnabled()) continue;
        QSignalSpy clicked(button.data(), &QAbstractButton::clicked);
        INFO("control " << button->metaObject()->className() << " "
                        << spokenName(button).toStdString());
        press(button);
        CHECK(clicked.count() == 1);
        pressed.insert(spokenName(button));
    }
    CHECK(pressed.size() >= 20);
}

TEST_CASE("pressing through assistive technology changes what a click changes",
          "[accessibility]") {
    World world;
    ui::MainWindow window(world.context());
    window.show();
    const auto press = [](QWidget* widget) {
        QAccessible::queryAccessibleInterface(widget)->actionInterface()->doAction(
            QAccessibleActionInterface::pressAction());
    };

    auto* feeds = window.iconRail()->findChild<QAbstractButton*>(QStringLiteral("rail.feeds"));
    press(feeds);
    CHECK(window.iconRail()->currentTab() == ui::RailTab::Feeds);

    window.switchTab(ui::RailTab::Settings);
    ui::SettingsPage* settings = window.settingsPage();
    auto* images =
        settings->findChild<QAbstractButton*>(QStringLiteral("reading.load_remote_images"));
    REQUIRE(images != nullptr);
    const bool before =
        world.storage.settings().value(QStringLiteral("reading.load_remote_images")).toBool();
    press(images);
    CHECK(world.storage.settings().value(QStringLiteral("reading.load_remote_images")).toBool()
          != before);

    window.readerPane()->showArticle(world.article);
    QAbstractButton* star = nullptr;
    for (QAbstractButton* button : window.readerPane()->findChildren<QAbstractButton*>()) {
        if (button->accessibleName() == QStringLiteral("Star")) star = button;
    }
    REQUIRE(star != nullptr);
    REQUIRE(waitUntil([&] { return star->isEnabled(); }));
    press(star);
    CHECK(waitUntil([&] {
        return test::countRows(world.storage,
                               "SELECT count(*) FROM article WHERE is_starred = 1")
            == 1;
    }));
    CHECK(waitUntil([&] { return star->isChecked(); }));
}
