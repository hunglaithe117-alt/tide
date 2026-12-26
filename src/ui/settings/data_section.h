// Storage, backup and diagnostics: the rows that do something rather than hold a value.
#pragma once

#include <QString>

#include "ui/app_context.h"
#include "ui/settings/form.h"

class QPushButton;

namespace tide::platform {
class ILoginItemBridge;
}
namespace tide::services {
class ImageCache;
class SettingsStore;
}  // namespace tide::services
namespace tide::storage {
class StorageEngine;
}

namespace tide::ui {

// Counts, on request, what the current retention settings would delete.
class RetentionPreviewRow : public SettingsRow {
    Q_OBJECT

public:
    RetentionPreviewRow(storage::StorageEngine& engine, const services::SettingsStore& settings);

private:
    RetentionPreviewRow(storage::StorageEngine& engine, const services::SettingsStore& settings,
                        QPushButton* button);
    void check();

    storage::StorageEngine& engine_;
    const services::SettingsStore& settings_;
    QPushButton* button_;
};

class ImageCacheRow : public SettingsRow {
    Q_OBJECT

public:
    explicit ImageCacheRow(services::ImageCache& cache);

private:
    ImageCacheRow(services::ImageCache& cache, QPushButton* button);
};

// "Open at login", which macOS may refuse until the user allows it in System Settings.
class LoginItemRow : public SettingsRow {
    Q_OBJECT

public:
    LoginItemRow(platform::ILoginItemBridge& bridge, const ThemeManager* theme);

private:
    LoginItemRow(platform::ILoginItemBridge& bridge, Switch* control);
    void refresh(const QString& error = {});

    platform::ILoginItemBridge& bridge_;
    Switch* switch_;
};

class DataSection : public SettingsColumn {
    Q_OBJECT

public:
    DataSection(const AppContext& context, SettingBinder& binder);

private:
    void addBackup();
    void addSearchIndex();
    void addLogs(SettingBinder& binder);

    AppContext context_;
};

}  // namespace tide::ui
