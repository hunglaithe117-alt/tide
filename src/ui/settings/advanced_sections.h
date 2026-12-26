// Additional Settings sub-sections: Integrations (Outbox), Publishing, AI (with kill-switch),
// Sync (FreshRSS), and Assistant (local MCP).
#pragma once

#include <QVector>

#include <memory>

#include "ui/app_context.h"
#include "ui/settings/form.h"

class QLineEdit;
class QListWidget;
class QPushButton;

namespace tide::services {
struct PublishSources;
}
namespace tide::storage {
struct PublishTarget;
}

namespace tide::ui {

class AiSection : public SettingsColumn {
    Q_OBJECT

public:
    AiSection(const AppContext& context, SettingBinder& binder, QWidget* parent = nullptr);
};

class SyncSection : public SettingsColumn {
    Q_OBJECT

public:
    SyncSection(const AppContext& context, SettingBinder& binder, QWidget* parent = nullptr);

protected:
    void showEvent(QShowEvent* event) override;

private:
    void refreshStatus();

    services::SyncService* sync_;
    QPushButton* syncNow_ = nullptr;
    SettingsRow* lastSynced_ = nullptr;
    SettingsRow* pending_ = nullptr;
    SettingsRow* lastError_ = nullptr;
};

class AssistantSection : public SettingsColumn {
    Q_OBJECT

public:
    AssistantSection(const AppContext& context, SettingBinder& binder, QWidget* parent = nullptr);
};

class BrowserExtensionSection : public SettingsColumn {
    Q_OBJECT

public:
    explicit BrowserExtensionSection(const AppContext& context, QWidget* parent = nullptr);

protected:
    void showEvent(QShowEvent* event) override;

private:
    void refreshStatus();
    void runQuickSetup();
    bool installHelper(QString* error);
    void uninstallHelper();
    QString extensionFolderPath() const;
    QString extensionIconPath() const;

    SettingsRow* statusRow_ = nullptr;
    SettingsRow* chromeRow_ = nullptr;
    QLabel* feedback_ = nullptr;
};

// The targets articles can be sent to, and the deliveries that failed. Addresses, tokens and keys
// go to the Keychain and are never shown again; a target is listed with its host alone.
class IntegrationsSection : public SettingsColumn {
    Q_OBJECT

public:
    IntegrationsSection(const AppContext& context, QWidget* parent = nullptr);

protected:
    void showEvent(QShowEvent* event) override;

private:
    void buildTargets();
    void buildForm(const ThemeManager* theme);
    void buildFailed();
    void refreshTargets();
    void refreshFailed();
    void updateForm();
    void editSelected();
    void deleteSelected();
    void resetForm();
    void save();

    services::OutboxWorker* outbox_;
    QString editingId_;  // Empty while adding.

    QListWidget* targets_ = nullptr;
    QPushButton* edit_ = nullptr;
    QPushButton* delete_ = nullptr;

    SettingsGroup* form_ = nullptr;
    QLineEdit* name_ = nullptr;
    ChoiceBox* kind_ = nullptr;
    QLineEdit* secret_ = nullptr;
    QLineEdit* signingKey_ = nullptr;
    QLineEdit* chat_ = nullptr;
    Switch* removeKey_ = nullptr;
    Switch* localhost_ = nullptr;
    SettingsRow* secretRow_ = nullptr;
    SettingsRow* signingRow_ = nullptr;
    SettingsRow* removeKeyRow_ = nullptr;
    SettingsRow* chatRow_ = nullptr;
    SettingsRow* localhostRow_ = nullptr;
    QPushButton* save_ = nullptr;
    QPushButton* cancel_ = nullptr;
    QLabel* status_ = nullptr;

    QListWidget* failed_ = nullptr;
    QPushButton* retry_ = nullptr;
    QPushButton* discard_ = nullptr;
};

// The folders that mirror a view as static files.
class PublishingSection : public SettingsColumn {
    Q_OBJECT

public:
    PublishingSection(const AppContext& context, QWidget* parent = nullptr);
    ~PublishingSection() override;

protected:
    void showEvent(QShowEvent* event) override;

private:
    void buildTargets();
    void buildForm(const ThemeManager* theme);
    void refresh();
    void listTargets();
    void fillSourceItems(qint64 wanted);
    void updateForm();
    void editSelected();
    void publishSelected();
    void deleteSelected();
    void resetForm();
    void save();
    void publish(qint64 targetId);
    const storage::PublishTarget* selected() const;

    services::PublishService* publish_;
    std::unique_ptr<services::PublishSources> sources_;
    std::unique_ptr<QVector<storage::PublishTarget>> known_;
    qint64 editingId_ = 0;  // 0 while adding.
    bool editingEnabled_ = true;
    qint64 wantedItem_ = 0;  // The folder, tag or search to select once the names are loaded.

    QListWidget* targets_ = nullptr;
    QPushButton* edit_ = nullptr;
    QPushButton* publishNow_ = nullptr;
    QPushButton* delete_ = nullptr;

    SettingsGroup* form_ = nullptr;
    QLineEdit* name_ = nullptr;
    ChoiceBox* source_ = nullptr;
    ChoiceBox* item_ = nullptr;
    QLineEdit* folder_ = nullptr;
    ChoiceBox* format_ = nullptr;
    Switch* json_ = nullptr;
    ChoiceBox* mode_ = nullptr;
    ChoiceBox* interval_ = nullptr;
    ChoiceBox* maxItems_ = nullptr;
    SettingsRow* itemRow_ = nullptr;
    SettingsRow* intervalRow_ = nullptr;
    QPushButton* save_ = nullptr;
    QPushButton* cancel_ = nullptr;
    QLabel* status_ = nullptr;
};

}  // namespace tide::ui
