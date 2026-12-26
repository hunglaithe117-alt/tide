#include "ui/settings/data_section.h"

#include <QDesktopServices>
#include <QFileInfo>
#include <QFuture>
#include <QLocale>
#include <QPushButton>
#include <QUrl>

#include <optional>

#include "core/log.h"
#include "platform/interfaces/login_item_bridge.h"
#include "services/image_cache.h"
#include "services/retention_service.h"
#include "services/settings_store.h"
#include "storage/backup_service.h"
#include "storage/repositories/search_index.h"
#include "storage/storage_engine.h"
#include "ui/settings/setting_labels.h"

namespace tide::ui {
namespace {

QPushButton* rowButton(const QString& text) {
    auto* button = new QPushButton(text);
    button->setAutoDefault(false);
    return button;
}

QString logLevelLabel(const QVariant& value) {
    const QString level = value.toString();
    if (level == QLatin1String("trace")) return DataSection::tr("Everything");
    if (level == QLatin1String("debug")) return DataSection::tr("Detailed");
    if (level == QLatin1String("info")) return DataSection::tr("Normal");
    if (level == QLatin1String("warn")) return DataSection::tr("Warnings");
    if (level == QLatin1String("error")) return DataSection::tr("Errors");
    if (level == QLatin1String("critical")) return DataSection::tr("Only failures");
    return DataSection::tr("Off");
}

}  // namespace

// ---- RetentionPreviewRow

RetentionPreviewRow::RetentionPreviewRow(storage::StorageEngine& engine,
                                         const services::SettingsStore& settings)
    : RetentionPreviewRow(engine, settings, rowButton(tr("Check"))) {}

RetentionPreviewRow::RetentionPreviewRow(storage::StorageEngine& engine,
                                         const services::SettingsStore& settings,
                                         QPushButton* button)
    : SettingsRow(tr("What would be deleted now"), {}, button),
      engine_(engine),
      settings_(settings),
      button_(button) {
    button_->setObjectName(QStringLiteral("retention.check"));
    connect(button_, &QPushButton::clicked, this, &RetentionPreviewRow::check);
    // An answer for other limits would be wrong.
    connect(&settings_, &services::SettingsStore::settingChanged, this,
            [this](const QString& key) {
                if (key.startsWith(QLatin1String("retention."))) setDetail({});
            });
}

void RetentionPreviewRow::check() {
    button_->setEnabled(false);
    // dryRun() captures the engine, not the service, so a local one is enough.
    services::RetentionService(engine_)
        .dryRun(services::RetentionService::policyFromSettings(settings_))
        .then(this, [this](QFuture<services::RetentionPreview> future) {
            button_->setEnabled(true);
            if (future.resultCount() == 0 || !future.result().error.isEmpty()) {
                setDetail(tr("The posts could not be counted."));
                return;
            }
            const services::RetentionPreview preview = future.result();
            int count = preview.globalCandidateCount;
            for (const services::RetentionCandidate& feed : preview.feeds) {
                count += feed.candidateCount;
            }
            setDetail(count == 0 ? tr("Nothing.")
                                 : tr("%1, at the next cleanup.").arg(articleLimitLabel(count)));
        });
}

// ---- ImageCacheRow

ImageCacheRow::ImageCacheRow(services::ImageCache& cache)
    : ImageCacheRow(cache, rowButton(tr("Clear"))) {}

ImageCacheRow::ImageCacheRow(services::ImageCache& cache, QPushButton* button)
    : SettingsRow(tr("In use"), bytesLabel(cache.diskBytes()), button) {
    connect(button, &QPushButton::clicked, &cache, &services::ImageCache::clear);
    connect(&cache, &services::ImageCache::diskBytesChanged, this,
            [this](qint64 bytes) { setDetail(bytesLabel(bytes)); });
}

// ---- LoginItemRow

LoginItemRow::LoginItemRow(platform::ILoginItemBridge& bridge, const ThemeManager* theme)
    : LoginItemRow(bridge, new Switch(theme)) {}

LoginItemRow::LoginItemRow(platform::ILoginItemBridge& bridge, Switch* control)
    : SettingsRow(tr("Open Tide at login"), {}, control), bridge_(bridge), switch_(control) {
    connect(switch_, &QAbstractButton::clicked, this, [this](bool on) {
        QString error;
        const bool done = bridge_.setLaunchAtLoginEnabled(on, &error);
        refresh(done ? QString() : tr("macOS refused: %1").arg(error));
    });
    refresh();
}

void LoginItemRow::refresh(const QString& error) {
    const platform::LoginItemStatus status = bridge_.status();
    switch_->setChecked(status == platform::LoginItemStatus::Enabled
                        || status == platform::LoginItemStatus::RequiresApproval);
    if (!error.isEmpty()) {
        setDetail(error);
    } else if (status == platform::LoginItemStatus::RequiresApproval) {
        setDetail(tr("Allow Tide in System Settings, General, Login Items."));
    } else {
        setDetail({});
    }
}

// ---- DataSection

DataSection::DataSection(const AppContext& context, SettingBinder& binder)
    : SettingsColumn(tr("Backup and logs"), tr("Settings"), context.theme), context_(context) {
    addBackup();
    addSearchIndex();
    addLogs(binder);
}

void DataSection::addBackup() {
    if (context_.backup == nullptr) return;
    storage::BackupService* backup = context_.backup;
    SettingsGroup* group = addGroup(tr("Backup"));
    QPushButton* button = rowButton(tr("Back up now"));
    button->setObjectName(QStringLiteral("backup.now"));
    const QString intro = tr("A copy of your feeds, posts, rules and settings. The newest %1 are "
                             "kept. Passwords stay in the Keychain and are not included.")
                              .arg(storage::kBackupKeep);
    SettingsRow* row = group->addRow(tr("Database"), intro, button);
    connect(button, &QPushButton::clicked, row, [backup, button, row] {
        button->setEnabled(false);
        row->setDetail(tr("Copying…"));
        backup->backupNow().then(row, [button, row](QFuture<storage::BackupResult> future) {
            button->setEnabled(true);
            if (future.resultCount() == 0) {
                row->setDetail(tr("The backup was stopped."));
                return;
            }
            const storage::BackupResult result = future.result();
            row->setDetail(result.ok ? tr("Saved %1 (%2).")
                                           .arg(QFileInfo(result.path).fileName(),
                                                bytesLabel(result.bytes))
                                     : tr("The backup failed: %1").arg(result.reason));
        });
    });
}

void DataSection::addSearchIndex() {
    if (context_.engine == nullptr) return;
    storage::StorageEngine* engine = context_.engine;
    SettingsGroup* group = addGroup(tr("Search"));
    QPushButton* button = rowButton(tr("Rebuild"));
    button->setObjectName(QStringLiteral("search.rebuild"));
    SettingsRow* row = group->addRow(
        tr("Search index"), tr("Only needed when search misses posts you can see."), button);
    connect(button, &QPushButton::clicked, row, [engine, button, row] {
        button->setEnabled(false);
        row->setDetail(tr("Rebuilding…"));
        engine
            ->submit(storage::StoragePriority::Interactive,
                     [](storage::StorageContext& context) {
                         const auto error = storage::rebuildSearchIndex(context.db);
                         return error ? error->message : QString();
                     })
            .then(row, [button, row](QFuture<QString> future) {
                button->setEnabled(true);
                const bool ok = future.resultCount() > 0 && future.result().isEmpty();
                row->setDetail(ok ? tr("Rebuilt.") : tr("The index could not be rebuilt."));
            });
    });
}

void DataSection::addLogs(SettingBinder& binder) {
    SettingsGroup* group = addGroup(tr("Logs"));
    const core::SettingSpec* spec =
        core::SettingsSchema::find(QStringLiteral("logging.level"));
    QVector<QVariant> levels;
    for (const QString& level : spec->allowedValues) levels.append(level);
    group->addRow(tr("Detail"), tr("Applies at once."),
                  binder.choice(spec->key, levels, logLevelLabel));

    QPushButton* open = rowButton(tr("Open folder"));
    connect(open, &QPushButton::clicked, this, [] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(core::Logger::defaultLogDirectory()));
    });
    group->addRow(tr("Log files"), tr("Addresses are shortened, so passwords do not end up in them."),
                  open);
}

}  // namespace tide::ui
