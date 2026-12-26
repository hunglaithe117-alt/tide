#include "ui/settings/settings_page.h"

#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#include "platform/interfaces/login_item_bridge.h"
#include "services/image_cache.h"
#include "services/settings_store.h"
#include "services/tts_controller.h"
#include "ui/rules/rules_editor.h"
#include "ui/settings/about_section.h"
#include "ui/settings/advanced_sections.h"
#include "ui/settings/data_section.h"
#include "ui/settings/form.h"
#include "ui/settings/setting_labels.h"
#include "ui/settings/shortcuts_section.h"
#include "ui/settings/theme_picker.h"

namespace tide::ui {
namespace {

const QString kHome = QStringLiteral("home");

QString lineHeightLabel(const QVariant& value) {
    return QLocale().toString(value.toDouble(), 'f', 2);
}

QString speechRateLabel(const QVariant& value) {
    return QStringLiteral("%1×").arg(QLocale().toString(value.toDouble(), 'g', 3));
}

QString fontLabel(const QVariant& value) {
    const QString family = value.toString();
    return family == QLatin1String("-apple-system") ? SettingsPage::tr("System") : family;
}

QVector<QVariant> readingFonts() {
    QVector<QVariant> fonts{QStringLiteral("-apple-system")};
    const QStringList installed = QFontDatabase::families();
    for (const char* family : {"Avenir Next", "Charter", "Georgia", "Helvetica Neue", "Menlo",
                               "Palatino", "Times New Roman", "Verdana"}) {
        if (installed.contains(QLatin1String(family))) fonts.append(QLatin1String(family));
    }
    return fonts;
}

QVector<QVariant> numbers(std::initializer_list<int> values) {
    QVector<QVariant> list;
    for (const int value : values) list.append(value);
    return list;
}

}  // namespace

SettingsPage::SettingsPage(const AppContext& context, QWidget* parent)
    : QWidget(parent),
      context_(context),
      binder_(new SettingBinder(context.settings, context.theme, this)),
      stack_(new QStackedWidget(this)) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(stack_);
    openSection(kHome);
}

void SettingsPage::openSection(const QString& id) {
    const QString section = id == kHome || factories_.contains(id) ? id : kHome;
    SettingsColumn*& page = pages_[section];
    if (page == nullptr) {
        page = section == kHome ? buildHome() : factories_.value(section)();
        page->setObjectName(section);
        stack_->addWidget(page);
        connect(page, &SettingsColumn::backRequested, this, [this, section] {
            openSection(kHome);
            if (LinkRow* row = rows_.value(section)) row->setFocus(Qt::BacktabFocusReason);
        });
    }
    stack_->setCurrentWidget(page);
}

QString SettingsPage::currentSection() const {
    return stack_->currentWidget()->objectName();
}

void SettingsPage::openRules() {
    if (rulesWindow_ == nullptr) rulesWindow_ = new RulesEditor(context_, this);
    rulesWindow_->show();
    rulesWindow_->raise();
    rulesWindow_->activateWindow();
}

SettingsColumn* SettingsPage::buildHome() {
    auto* page = new SettingsColumn(tr("Settings"), {}, context_.theme);
    addAppearance(page);
    addSections(page);
    addReading(page);
    addRefreshing(page);
    addNotifications(page);
    addStorage(page);
    addSystem(page);
    return page;
}

void SettingsPage::addAppearance(SettingsColumn* page) {
    SettingsGroup* group = page->addGroup(tr("Appearance"));
    group->addRow(new ThemePicker(context_.settings, context_.theme));
}

void SettingsPage::addReading(SettingsColumn* page) {
    SettingsGroup* text = page->addGroup(tr("Article text"));
    text->addRow(tr("Font"), {},
                 binder_->choice(QStringLiteral("reading.font_family"), readingFonts(), fontLabel));
    text->addRow(tr("Text size"), {},
                 binder_->choice(QStringLiteral("reading.font_size_px"),
                                 numbers({12, 13, 14, 15, 16, 17, 18, 20, 22, 24, 28}),
                                 pixelsLabel));
    text->addRow(tr("Line height"), {},
                 binder_->choice(QStringLiteral("reading.line_height"),
                                 {1.2, 1.35, 1.45, 1.55, 1.7, 1.85, 2.0}, lineHeightLabel));
    text->addRow(tr("Column width"), {},
                 binder_->choice(QStringLiteral("reading.max_width_px"),
                                 numbers({560, 640, 720, 800, 900, 1000}), pixelsLabel));

    SettingsGroup* posts = page->addGroup(tr("Opening posts"));
    posts->addRow(tr("Get the full text"),
                  tr("When a feed sends only the beginning of a post, read the rest from its page."),
                  binder_->toggle(QStringLiteral("reading.auto_extract_truncated")));
    posts->addRow(tr("Load images"),
                  tr("Off: images wait for a click, and sites cannot see what you open."),
                  binder_->toggle(QStringLiteral("reading.load_remote_images")));

    SettingsGroup* duplicates = page->addGroup(tr("Duplicates"));
    duplicates->addRow(tr("Group the same story"), tr("Show it once, with its other sources."),
                       binder_->toggle(QStringLiteral("reading.collapse_duplicates")));
    duplicates->addRow(tr("Published within"), {},
                       binder_->choice(QStringLiteral("reading.duplicate_window_hours"),
                                       numbers({24, 72, 168, 336, 720}), hoursLabel));
    duplicates->addRow(tr("Reading one marks all as read"), {},
                       binder_->toggle(QStringLiteral("reading.mark_duplicates_read")));

    SettingsGroup* listening = page->addGroup(tr("Listening"));
    listening->addRow(tr("Speed"), {},
                      binder_->choice(QStringLiteral("tts.rate"),
                                      {0.75, 1.0, 1.25, 1.5, 1.75, 2.0, 2.5}, speechRateLabel));
    if (context_.tts != nullptr) {
        QVector<platform::SpeechVoice> voices = context_.tts->voices();
        std::sort(voices.begin(), voices.end(), [](const auto& a, const auto& b) {
            return std::pair(a.language, a.name) < std::pair(b.language, b.name);
        });
        QHash<QString, QString> names;
        QVector<QVariant> identifiers{QString()};
        for (const platform::SpeechVoice& voice : std::as_const(voices)) {
            identifiers.append(voice.identifier);
            names.insert(voice.identifier,
                         QStringLiteral("%1 (%2)").arg(voice.name, voice.language));
        }
        ChoiceBox* voice = binder_->choice(
            QStringLiteral("tts.voice"), identifiers, [names](const QVariant& value) {
                if (value.toString().isEmpty()) return SettingsPage::tr("System voice");
                return names.value(value.toString(), SettingsPage::tr("Voice not installed"));
            });
        voice->setMaximumWidth(220);
        listening->addRow(tr("Voice"), {}, voice);
    }
}

void SettingsPage::addRefreshing(SettingsColumn* page) {
    SettingsGroup* group = page->addGroup(tr("Checking for new posts"));
    group->addRow(tr("Check every"), tr("A feed can have its own interval."),
                  binder_->choice(QStringLiteral("polling.default_interval_min"),
                                  numbers({1, 5, 10, 15, 30, 60, 120, 240, 480, 1440}),
                                  minutesLabel));
    group->addRow(tr("Pause while you are away"), tr("When the screen is locked or idle."),
                  binder_->toggle(QStringLiteral("polling.pause_on_lock_idle")));
    group->addRow(tr("Allow feeds on the local network"),
                  tr("Lets feeds reach this Mac and devices near it. Leave off unless you host "
                     "feeds yourself."),
                  binder_->toggle(QStringLiteral("network.allow_local_feeds")));
}

void SettingsPage::addNotifications(SettingsColumn* page) {
    SettingsGroup* group = page->addGroup(tr("Notifications"));
    group->addRow(tr("Notify about new posts"), tr("Each feed can be turned off separately."),
                  binder_->toggle(QStringLiteral("notifications.enabled")));
    group->addRow(tr("Unread count on the Dock icon"), {},
                  binder_->toggle(QStringLiteral("notifications.dock_badge")));
    group->addRow(tr("Quiet hours"), tr("Hold notifications during these hours."),
                  binder_->toggle(QStringLiteral("notifications.quiet_hours_enabled")));

    auto* hours = new QWidget;
    auto* layout = new QHBoxLayout(hours);
    layout->setContentsMargins(0, 0, 0, 0);
    QWidget* start = binder_->clock(QStringLiteral("notifications.quiet_start"));
    QWidget* end = binder_->clock(QStringLiteral("notifications.quiet_end"));
    start->setAccessibleName(tr("Quiet hours start"));
    end->setAccessibleName(tr("Quiet hours end"));
    layout->addWidget(start);
    layout->addWidget(new QLabel(tr("to")));
    layout->addWidget(end);
    SettingsRow* row = group->addRow(tr("From"), {}, hours);
    binder_->watch(QStringLiteral("notifications.quiet_hours_enabled"), row,
                   [row](const QVariant& on) { row->setEnabled(on.toBool()); });
}

void SettingsPage::addStorage(SettingsColumn* page) {
    SettingsGroup* group = page->addGroup(tr("Keeping posts"));
    group->addRow(tr("Per feed"), {},
                  binder_->choice(QStringLiteral("retention.per_feed_default"),
                                  numbers({100, 200, 500, 1000, 2000, 5000, 0}),
                                  articleLimitLabel));
    group->addRow(tr("In total"), {},
                  binder_->choice(QStringLiteral("retention.global_max"),
                                  numbers({50'000, 100'000, 200'000, 500'000, 0}),
                                  articleLimitLabel));
    group->addRow(tr("Protect unread posts for"), {},
                  binder_->choice(QStringLiteral("retention.protect_unread_days"),
                                  numbers({7, 14, 30, 60, 90, 365}), daysLabel));
    if (context_.engine != nullptr && context_.settings != nullptr) {
        group->addRow(new RetentionPreviewRow(*context_.engine, *context_.settings));
    }
    group->setNote(tr("The oldest posts are deleted first. Starred posts are never deleted."));

    SettingsGroup* cache = page->addGroup(tr("Image cache"));
    cache->addRow(tr("Largest size"), {},
                  binder_->choice(QStringLiteral("cache.image_max_mb"),
                                  numbers({50, 100, 200, 500, 1000, 2000}), megabytesLabel));
    if (context_.imageCache != nullptr) cache->addRow(new ImageCacheRow(*context_.imageCache));
}

void SettingsPage::addSystem(SettingsColumn* page) {
    if (context_.loginItem == nullptr) return;
    if (context_.loginItem->status() == platform::LoginItemStatus::Unavailable) return;
    SettingsGroup* group = page->addGroup(tr("System"));
    group->addRow(new LoginItemRow(*context_.loginItem, context_.theme));
}

void SettingsPage::addSections(SettingsColumn* page) {
    SettingsGroup* tools = page->addGroup();
    if (context_.engine != nullptr) {
        auto* rules = new LinkRow(Icon::Sliders, tr("Rules"), context_.theme);
        rules->setObjectName(QStringLiteral("link.rules"));
        connect(rules, &QAbstractButton::clicked, this, &SettingsPage::openRules);
        tools->addRow(rules);
    }
    if (context_.settings != nullptr) {
        addSection(tools, QStringLiteral("shortcuts"),
                   [this] { return new ShortcutsSection(*context_.settings, context_.theme); },
                   new LinkRow(Icon::Edit, tr("Keyboard shortcuts"), context_.theme));
    }
    if (context_.engine != nullptr) {
        addSection(tools, QStringLiteral("data"),
                   [this] { return new DataSection(context_, *binder_); },
                   new LinkRow(Icon::Folder, tr("Backup and logs"), context_.theme));
    }
    if (context_.outbox != nullptr) {
        addSection(tools, QStringLiteral("integrations"),
                   [this] { return new IntegrationsSection(context_); },
                   new LinkRow(Icon::Share, tr("Integrations"), context_.theme));
    }
    if (context_.publish != nullptr) {
        addSection(tools, QStringLiteral("publishing"),
                   [this] { return new PublishingSection(context_); },
                   new LinkRow(Icon::Feeds, tr("Publishing"), context_.theme));
    }
    if (context_.settings != nullptr) {
        addSection(tools, QStringLiteral("ai"),
                   [this] { return new AiSection(context_, *binder_); },
                   new LinkRow(Icon::Sparkle, tr("AI"), context_.theme));
        addSection(tools, QStringLiteral("sync"),
                   [this] { return new SyncSection(context_, *binder_); },
                   new LinkRow(Icon::Refresh, tr("Sync"), context_.theme));
        addSection(tools, QStringLiteral("assistant"),
                   [this] { return new AssistantSection(context_, *binder_); },
                   new LinkRow(Icon::Search, tr("AI assistant (MCP)"), context_.theme));
    }
    addSection(tools, QStringLiteral("extension"),
               [this] { return new BrowserExtensionSection(context_); },
               new LinkRow(Icon::Globe, tr("Browser extension"), context_.theme));
    addSection(tools, QStringLiteral("about"),
               [this] { return new AboutSection(context_.theme); },
               new LinkRow(Icon::Newspaper, tr("About Tide"), context_.theme));
}

LinkRow* SettingsPage::addSection(SettingsGroup* group, const QString& id, const Factory& factory,
                                  LinkRow* row) {
    factories_.insert(id, factory);
    rows_.insert(id, row);
    row->setObjectName(QStringLiteral("link.") + id);
    connect(row, &QAbstractButton::clicked, this, [this, id] {
        openSection(id);
        if (auto* back = pages_.value(id)->findChild<QAbstractButton*>(QStringLiteral("back"))) {
            back->setFocus(Qt::TabFocusReason);
        }
    });
    group->addRow(row);
    return row;
}

}  // namespace tide::ui
