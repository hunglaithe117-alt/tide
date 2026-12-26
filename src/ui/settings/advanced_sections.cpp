#include "ui/settings/advanced_sections.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPixmap>
#include <QProcess>
#include <QPushButton>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

#include "platform/interfaces/keychain_bridge.h"
#include "services/ai_service.h"
#include "services/native_host.h"
#include "services/outbox_worker.h"
#include "services/publish_service.h"
#include "services/settings_store.h"
#include "services/sync_service.h"

namespace tide::ui {
namespace {

QPushButton* actionButton(const QString& text, const char* objectName) {
    auto* button = new QPushButton(text);
    button->setAutoDefault(false);
    button->setObjectName(QLatin1String(objectName));
    return button;
}

QWidget* sideBySide(std::initializer_list<QWidget*> widgets) {
    auto* holder = new QWidget;
    auto* layout = new QHBoxLayout(holder);
    layout->setContentsMargins(14, 9, 14, 9);
    layout->setSpacing(8);
    for (QWidget* widget : widgets) layout->addWidget(widget);
    layout->addStretch(1);
    return holder;
}

QLineEdit* lineEdit(const char* objectName, const QString& placeholder, bool secret = false) {
    auto* edit = new QLineEdit;
    edit->setObjectName(QLatin1String(objectName));
    edit->setPlaceholderText(placeholder);
    edit->setMinimumWidth(200);
    if (secret) edit->setEchoMode(QLineEdit::Password);
    return edit;
}

QListWidget* itemList(const char* objectName, const QString& accessibleName) {
    auto* list = new QListWidget;
    list->setObjectName(QLatin1String(objectName));
    list->setAccessibleName(accessibleName);
    list->setWordWrap(true);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setMaximumHeight(150);
    return list;
}

ChoiceBox* choiceBox(const char* objectName,
                     std::initializer_list<std::pair<QString, QVariant>> entries) {
    auto* box = new ChoiceBox;
    box->setObjectName(QLatin1String(objectName));
    for (const auto& [text, value] : entries) box->addItem(text, value);
    return box;
}

qint64 selectedId(const QListWidget* list) {
    const QListWidgetItem* item = list->currentItem();
    return item != nullptr && item->isSelected() ? item->data(Qt::UserRole).toLongLong() : 0;
}

bool confirmed(QWidget* parent, const QString& title, const QString& text, const QString& action) {
    QMessageBox box(QMessageBox::Warning, title, text, QMessageBox::Cancel, parent);
    box.setTextFormat(Qt::PlainText);
    QPushButton* yes = box.addButton(action, QMessageBox::DestructiveRole);
    box.setDefaultButton(QMessageBox::Cancel);
    box.exec();
    return box.clickedButton() == yes;
}

}  // namespace

// ---- AiSection (with strict kill-switch: hides/disables all AI configuration when off)

AiSection::AiSection(const AppContext& context, SettingBinder& binder, QWidget* parent)
    : SettingsColumn(tr("AI"), tr("Settings"), context.theme, parent) {
    SettingsGroup* toggleGroup = addGroup(tr("Opt-in AI"));
    toggleGroup->addRow(
        tr("Enable AI summaries and translation"),
        tr("Off by default. When off, Tide sends nothing to any AI server."),
        binder.toggle(QStringLiteral("ai.enabled")));
    toggleGroup->setNote(
        tr("When on, article titles and text are sent to the server at the Base URL below: when "
           "you summarise or translate an article, and when an AI rule checks new articles. If "
           "that server is not on this Mac, they leave your computer."));

    SettingsGroup* configGroup = addGroup(tr("Model endpoint"));
    configGroup->setObjectName(QStringLiteral("ai.configGroup"));
    configGroup->addRow(tr("Base URL"), tr("OpenAI-compatible endpoint (e.g. Ollama or API URL)."),
                        binder.text(QStringLiteral("ai.base_url"),
                                    QStringLiteral("http://127.0.0.1:11434/v1")));
    configGroup->addRow(tr("Model"), {},
                        binder.text(QStringLiteral("ai.model"), QStringLiteral("llama3.2")));
    configGroup->addRow(
        tr("Translation language"), tr("ISO language code (blank = system language)."),
        binder.text(QStringLiteral("ai.target_language"), QStringLiteral("en")));

    auto* apiKeyEdit = new QLineEdit;
    apiKeyEdit->setEchoMode(QLineEdit::Password);
    apiKeyEdit->setPlaceholderText(tr("Stored in macOS Keychain"));
    apiKeyEdit->setAccessibleName(tr("AI API key"));
    auto* saveKeyBtn = new QPushButton(tr("Save key"));
    saveKeyBtn->setAutoDefault(false);
    auto* keyStatus = mutedLabel({});
    connect(saveKeyBtn, &QPushButton::clicked, this, [context, apiKeyEdit, keyStatus] {
        if (context.keychain == nullptr) {
            keyStatus->setText(tr("Keychain unavailable."));
            return;
        }
        QString err;
        const bool ok = apiKeyEdit->text().isEmpty()
                            ? context.keychain->deleteSecret(QStringLiteral("ai.api_key"), &err)
                            : context.keychain->setSecret(QStringLiteral("ai.api_key"),
                                                          apiKeyEdit->text(), &err);
        keyStatus->setText(ok ? tr("Key updated in Keychain.") : err);
        apiKeyEdit->clear();
    });
    configGroup->addRow(tr("API key"), {}, apiKeyEdit);
    configGroup->addRow(tr("Keychain"), {}, saveKeyBtn);
    configGroup->addRow(keyStatus);

    if (context.ai != nullptr) {
        auto* testBtn = new QPushButton(tr("Test connection"));
        testBtn->setAutoDefault(false);
        auto* testStatus = mutedLabel({});
        connect(testBtn, &QPushButton::clicked, this, [this, ai = context.ai, testBtn, testStatus] {
            testBtn->setEnabled(false);
            testStatus->setText(tr("Testing..."));
            ai->testConnection().then(this, [testBtn, testStatus](const services::AiResult& res) {
                testBtn->setEnabled(true);
                testStatus->setText(res.ok() ? tr("Connection succeeded.") : res.message);
            });
        });
        configGroup->addRow(tr("Connection"), {}, testBtn);
        configGroup->addRow(testStatus);
    }

    binder.watch(QStringLiteral("ai.enabled"), configGroup,
                 [configGroup](const QVariant& on) { configGroup->setVisible(on.toBool()); });
}

// ---- SyncSection

SyncSection::SyncSection(const AppContext& context, SettingBinder& binder, QWidget* parent)
    : SettingsColumn(tr("Sync"), tr("Settings"), context.theme, parent), sync_(context.sync) {
    SettingsGroup* group = addGroup(tr("Self-hosted sync (FreshRSS / Google Reader API)"));
    auto* urlEdit =
        lineEdit("sync.url", QStringLiteral("https://freshrss.example.com/api/greader.php"));
    urlEdit->setAccessibleName(tr("FreshRSS server URL"));
    auto* userEdit = lineEdit("sync.user", tr("Username"));
    userEdit->setAccessibleName(tr("FreshRSS username"));
    auto* passEdit = lineEdit("sync.password", tr("API password (stored in Keychain)"), true);
    passEdit->setAccessibleName(tr("FreshRSS API password"));
    if (context.settings != nullptr) {
        urlEdit->setText(context.settings->value(QStringLiteral("sync.server_url")).toString());
        userEdit->setText(context.settings->value(QStringLiteral("sync.username")).toString());
    }
    group->addRow(tr("Server URL"), {}, urlEdit);
    group->addRow(tr("Username"), {}, userEdit);
    group->addRow(tr("API password"), {}, passEdit);

    auto* status = mutedLabel({});
    status->setObjectName(QStringLiteral("sync.status"));
    QPushButton* connectBtn = actionButton(tr("Connect && Sync"), "sync.connect");
    syncNow_ = actionButton(tr("Sync now"), "sync.now");
    QPushButton* disconnectBtn = actionButton(tr("Disconnect && Clean"), "sync.disconnect");
    group->addRow(sideBySide({connectBtn, syncNow_}));
    group->addRow(tr("Disconnect"), tr("Removes the saved login and clears the sync state."),
                  disconnectBtn);
    group->addRow(status);

    SettingsGroup* state = addGroup(tr("Status"));
    lastSynced_ = state->addRow(tr("Last synced"), tr("Never"), nullptr);
    lastSynced_->setObjectName(QStringLiteral("sync.lastSynced"));
    pending_ = state->addRow(tr("Changes waiting to be sent"), QStringLiteral("0"), nullptr);
    pending_->setObjectName(QStringLiteral("sync.pending"));
    lastError_ = state->addRow(tr("Last error"), tr("None"), nullptr);
    lastError_->setObjectName(QStringLiteral("sync.lastError"));

    const auto showResult = [status](const services::SyncRunResult& r) {
        status->setText(r.ok ? tr("Synced cleanly.") : r.error);
    };

    syncNow_->setEnabled(false);
    if (sync_ != nullptr) {
        connect(connectBtn, &QPushButton::clicked, this,
                [this, urlEdit, userEdit, passEdit, status, showResult] {
                    status->setText(tr("Connecting..."));
                    sync_->connectFreshRss(urlEdit->text(), userEdit->text(), passEdit->text())
                        .then(this, [this, passEdit, status, showResult](const QString& err) {
                            passEdit->clear();
                            if (!err.isEmpty()) {
                                status->setText(err);
                                return;
                            }
                            status->setText(tr("Connected. Syncing..."));
                            refreshStatus();
                            sync_->syncNow().then(this, showResult);
                        });
                });
        connect(syncNow_, &QPushButton::clicked, this, [this, status, showResult] {
            status->setText(tr("Syncing..."));
            sync_->syncNow().then(this, showResult);
        });
        connect(disconnectBtn, &QPushButton::clicked, this, [this, status] {
            sync_->disconnectAndClean().then(this, [this, status](bool ok) {
                status->setText(ok ? tr("Disconnected and cleaned local sync state.")
                                   : tr("Failed to clean sync state."));
                refreshStatus();
            });
        });
        connect(sync_, &services::SyncService::syncFinished, this, [this] { refreshStatus(); });
        refreshStatus();
    } else {
        connectBtn->setEnabled(false);
        disconnectBtn->setEnabled(false);
    }
    Q_UNUSED(binder)
}

void SyncSection::showEvent(QShowEvent* event) {
    SettingsColumn::showEvent(event);
    refreshStatus();
}

void SyncSection::refreshStatus() {
    if (sync_ == nullptr) return;
    sync_->status().then(this, [this](const services::SyncStatus& s) {
        syncNow_->setEnabled(s.connected);
        lastSynced_->setDetail(s.lastSuccess > 0
                                   ? QLocale().toString(
                                         QDateTime::fromSecsSinceEpoch(s.lastSuccess),
                                         QLocale::ShortFormat)
                                   : tr("Never"));
        pending_->setDetail(QString::number(s.pending));
        lastError_->setDetail(s.lastError.isEmpty() ? tr("None") : s.lastError);
    });
}

// ---- AssistantSection (local read-only MCP)

AssistantSection::AssistantSection(const AppContext& context, SettingBinder& binder,
                                   QWidget* parent)
    : SettingsColumn(tr("AI assistant (MCP)"), tr("Settings"), context.theme, parent) {
    SettingsGroup* group = addGroup(tr("Local MCP server"));
    group->addRow(tr("Allow local MCP access (`Tide --mcp`)"),
                  tr("Off by default. Read-only access over stdio for local AI assistants."),
                  binder.toggle(QStringLiteral("mcp.enabled")));
    group->setNote(tr("Command: Tide --mcp. Never exposes secrets or modifies feeds."));
}

// ---- BrowserExtensionSection (Chrome / Chromium RSS clipper + Native Messaging host)

namespace {

QString chromeNativeManifestDir() {
#if defined(Q_OS_MACOS)
    return QDir::homePath()
           + QStringLiteral("/Library/Application Support/Google/Chrome/NativeMessagingHosts");
#else
    const QString xdgConfig = qEnvironmentVariable("XDG_CONFIG_HOME").trimmed();
    const QString base = xdgConfig.isEmpty() ? QDir::homePath() + QStringLiteral("/.config")
                                             : xdgConfig;
    return base + QStringLiteral("/google-chrome/NativeMessagingHosts");
#endif
}

QStringList allChromiumManifestDirs() {
#if defined(Q_OS_MACOS)
    const QString base = QDir::homePath() + QStringLiteral("/Library/Application Support");
    return {
        base + QStringLiteral("/Google/Chrome/NativeMessagingHosts"),
        base + QStringLiteral("/Chromium/NativeMessagingHosts"),
        base + QStringLiteral("/BraveSoftware/Brave-Browser/NativeMessagingHosts"),
        base + QStringLiteral("/Arc/User Data/NativeMessagingHosts"),
        base + QStringLiteral("/Microsoft Edge/NativeMessagingHosts"),
    };
#else
    const QString xdgConfig = qEnvironmentVariable("XDG_CONFIG_HOME").trimmed();
    const QString base = xdgConfig.isEmpty() ? QDir::homePath() + QStringLiteral("/.config")
                                             : xdgConfig;
    return {
        base + QStringLiteral("/google-chrome/NativeMessagingHosts"),
        base + QStringLiteral("/chromium/NativeMessagingHosts"),
        base + QStringLiteral("/BraveSoftware/Brave-Browser/NativeMessagingHosts"),
        base + QStringLiteral("/microsoft-edge/NativeMessagingHosts"),
    };
#endif
}

QString nativeHostWrapperPath() {
#if defined(Q_OS_MACOS)
    return QDir::homePath() + QStringLiteral("/Library/Application Support/Tide/tide-native-host");
#else
    const QString xdgData = qEnvironmentVariable("XDG_DATA_HOME").trimmed();
    const QString base =
        xdgData.isEmpty() ? QDir::homePath() + QStringLiteral("/.local/share") : xdgData;
    return base + QStringLiteral("/Tide/tide-native-host");
#endif
}

QString extractWrapperExecutable(const QString& wrapperPath) {
    QFile file(wrapperPath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    const QString text = QString::fromUtf8(file.readAll());
    const qsizetype execPos = text.indexOf(QLatin1String("exec "));
    if (execPos < 0) return {};
    qsizetype i = execPos + 5;
    while (i < text.size() && text[i].isSpace()) ++i;
    QString out;
    bool inSingle = false;
    bool inDouble = false;
    while (i < text.size()) {
        const QChar c = text[i];
        if (inSingle) {
            if (c == QLatin1Char('\'')) {
                inSingle = false;
            } else {
                out.append(c);
            }
            ++i;
            continue;
        }
        if (inDouble) {
            if (c == QLatin1Char('\\') && i + 1 < text.size()) {
                out.append(text[i + 1]);
                i += 2;
                continue;
            }
            if (c == QLatin1Char('"')) {
                inDouble = false;
            } else {
                out.append(c);
            }
            ++i;
            continue;
        }
        if (c == QLatin1Char('\'')) {
            inSingle = true;
            ++i;
            continue;
        }
        if (c == QLatin1Char('"')) {
            inDouble = true;
            ++i;
            continue;
        }
        if (c == QLatin1Char('\\') && i + 1 < text.size()) {
            out.append(text[i + 1]);
            i += 2;
            continue;
        }
        if (c.isSpace()) break;
        out.append(c);
        ++i;
    }
    return out;
}

QString detectGoogleChromeApp() {
#if defined(Q_OS_MACOS)
    const QStringList candidates = {
        QStringLiteral("/Applications/Google Chrome.app"),
        QDir::homePath() + QStringLiteral("/Applications/Google Chrome.app"),
    };
    for (const QString& path : candidates) {
        if (QFileInfo::exists(path)) return path;
    }
    return {};
#else
    for (const char* bin : {"google-chrome", "google-chrome-stable", "chromium",
                            "chromium-browser"}) {
        const QString found = QStandardPaths::findExecutable(QLatin1String(bin));
        if (!found.isEmpty()) return found;
    }
    return {};
#endif
}

bool openChromeExtensionsPage(const QString& chromeTarget) {
    if (chromeTarget.isEmpty()) return false;
#if defined(Q_OS_MACOS)
    return QProcess::startDetached(
        QStringLiteral("/usr/bin/open"),
        {QStringLiteral("-a"), chromeTarget, QStringLiteral("chrome://extensions/")});
#else
    return QProcess::startDetached(chromeTarget, {QStringLiteral("chrome://extensions/")});
#endif
}

bool revealFolderInFileManager(const QString& dir) {
#if defined(Q_OS_MACOS)
    if (QProcess::startDetached(QStringLiteral("/usr/bin/open"), {QStringLiteral("-R"), dir})) {
        return true;
    }
#endif
    return QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

}  // namespace

BrowserExtensionSection::BrowserExtensionSection(const AppContext& context, QWidget* parent)
    : SettingsColumn(tr("Browser extension"), tr("Settings"), context.theme, parent) {
    // Hero introduction card.
    SettingsGroup* introGroup = addGroup();
    auto* hero = new QWidget;
    auto* heroLayout = new QHBoxLayout(hero);
    heroLayout->setContentsMargins(14, 14, 14, 14);
    heroLayout->setSpacing(14);

    auto* iconLabel = new QLabel(hero);
    iconLabel->setFixedSize(56, 56);
    iconLabel->setAlignment(Qt::AlignCenter);
    const QString iconPath = extensionIconPath();
    if (!iconPath.isEmpty()) {
        QPixmap pm(iconPath);
        if (!pm.isNull()) {
            iconLabel->setPixmap(pm.scaled(56, 56, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        }
    }
    heroLayout->addWidget(iconLabel, 0, Qt::AlignTop);

    auto* textCol = new QVBoxLayout;
    textCol->setContentsMargins(0, 0, 0, 0);
    textCol->setSpacing(4);
    auto* heading = new QLabel(tr("Tide RSS Clipper for Chrome"), hero);
    QFont headingFont = heading->font();
    headingFont.setPixelSize(15);
    headingFont.setWeight(QFont::DemiBold);
    heading->setFont(headingFont);
    textCol->addWidget(heading);
    textCol->addWidget(mutedLabel(
        tr("Scan any webpage and subscribe to its RSS feeds straight from Chrome — "
           "without switching to Tide."),
        hero, 12));
    heroLayout->addLayout(textCol, 1);
    introGroup->addRow(hero);

    // Feature highlights.
    SettingsGroup* featuresGroup = addGroup(tr("What it does"));
    featuresGroup->addRow(tr("Auto-detects feeds"),
                          tr("Finds RSS, Atom, JSON Feed, YouTube channels and playlists, "
                             "Reddit subreddits and posts, and GitHub releases/commits."),
                          nullptr);
    featuresGroup->addRow(tr("Works when Tide is closed"),
                          tr("Saves new feeds directly into your local library and fetches "
                             "them the next time Tide opens."),
                          nullptr);
    featuresGroup->addRow(tr("Instant sync when open"),
                          tr("Adds feeds straight into the sidebar and begins fetching right away."),
                          nullptr);

    // Primary one-click guided setup.
    SettingsGroup* setupGroup = addGroup(tr("Quick setup for Chrome"));
    statusRow_ = setupGroup->addRow(
        tr("Native helper"),
        tr("Lets Chrome talk to Tide directly on this Mac."),
        mutedLabel({}));
    chromeRow_ = setupGroup->addRow(tr("Google Chrome"), {}, mutedLabel({}));

    auto* quickSetupBtn = actionButton(tr("Set up for Chrome"), "extension.quickSetup");
    quickSetupBtn->setDefault(false);
    quickSetupBtn->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: #0d9488; color: white; font-weight: 600; "
        "border-radius: 7px; padding: 6px 14px; border: none; }"
        "QPushButton:hover { background-color: #0f766e; }"
        "QPushButton:pressed { background-color: #115e59; }"));
    auto* revealBtn = actionButton(tr("Reveal folder"), "extension.openFolder");
    setupGroup->addRow(sideBySide({quickSetupBtn, revealBtn}));

    feedback_ = mutedLabel({});
    feedback_->setObjectName(QStringLiteral("extension.feedback"));
    setupGroup->addRow(feedback_);
    setupGroup->setNote(
        tr("Google Chrome blocks silent installs of local extensions for security. "
           "Clicking \"Set up for Chrome\" installs the helper, copies the folder path, "
           "opens chrome://extensions, and highlights the extension folder in Finder."));

    // Clear 3-step visual walkthrough.
    SettingsGroup* stepsGroup = addGroup(tr("Finish in Chrome (one time)"));
    stepsGroup->addRow(tr("1. Turn on Developer mode"),
                       tr("Use the toggle in the top-right corner of chrome://extensions."),
                       nullptr);
    stepsGroup->addRow(tr("2. Add the extension folder"),
                       tr("Drag the highlighted \"chrome-extension\" folder into Chrome, "
                          "or click Load unpacked and press Cmd+Shift+G, Cmd+V."),
                       nullptr);
    stepsGroup->addRow(tr("3. Pin Tide to the toolbar"),
                       tr("Click the puzzle icon in Chrome and pin Tide RSS Clipper "
                          "to see the live feed count badge on every site."),
                       nullptr);

    // Manual / advanced controls.
    SettingsGroup* advGroup = addGroup(tr("Advanced"));
    const QString extId = QString::fromLatin1(services::kChromeExtensionId);
    auto* copyIdBtn = actionButton(tr("Copy ID"), "extension.copyId");
    advGroup->addRow(tr("Extension ID"), extId, copyIdBtn);

    auto* installBtn = actionButton(tr("Install / repair helper"), "extension.install");
    auto* uninstallBtn = actionButton(tr("Remove helper"), "extension.uninstall");
    advGroup->addRow(sideBySide({installBtn, uninstallBtn}));

    connect(quickSetupBtn, &QPushButton::clicked, this, &BrowserExtensionSection::runQuickSetup);
    connect(installBtn, &QPushButton::clicked, this, [this] {
        QString err;
        if (installHelper(&err)) {
            feedback_->setText(tr("Chrome helper installed. You can now add feeds from Chrome."));
        } else {
            feedback_->setText(err);
        }
        refreshStatus();
    });
    connect(uninstallBtn, &QPushButton::clicked, this, [this] {
        uninstallHelper();
        feedback_->setText(tr("Chrome helper removed."));
        refreshStatus();
    });
    connect(copyIdBtn, &QPushButton::clicked, this, [this, extId] {
        if (QClipboard* cb = QGuiApplication::clipboard()) {
            cb->setText(extId);
            feedback_->setText(tr("Extension ID copied."));
        }
    });
    connect(revealBtn, &QPushButton::clicked, this, [this] {
        const QString dir = extensionFolderPath();
        if (dir.isEmpty()) {
            feedback_->setText(tr("Extension folder not found."));
            return;
        }
        if (QClipboard* cb = QGuiApplication::clipboard()) {
            cb->setText(dir);
        }
        revealFolderInFileManager(dir);
        feedback_->setText(tr("Extension folder opened and path copied."));
    });

    refreshStatus();
}

void BrowserExtensionSection::showEvent(QShowEvent* event) {
    SettingsColumn::showEvent(event);
    refreshStatus();
}

void BrowserExtensionSection::runQuickSetup() {
    QString err;
    if (!installHelper(&err)) {
        feedback_->setText(err);
        refreshStatus();
        return;
    }

    const QString dir = extensionFolderPath();
    if (dir.isEmpty()) {
        feedback_->setText(
            tr("Helper installed, but the chrome-extension folder could not be found."));
        refreshStatus();
        return;
    }

    if (QClipboard* cb = QGuiApplication::clipboard()) {
        cb->setText(dir);
    }

    const QString chromeApp = detectGoogleChromeApp();
    const bool openedChrome = openChromeExtensionsPage(chromeApp);
    revealFolderInFileManager(dir);

    if (openedChrome) {
        feedback_->setText(
            tr("Ready! Helper installed, folder path copied, chrome://extensions opened, "
               "and the folder is shown. Turn on Developer mode and drag "
               "the folder into Chrome."));
    } else {
        feedback_->setText(
            tr("Helper installed and folder path copied. Open chrome://extensions in your "
               "browser, turn on Developer mode, and drag the folder in."));
    }
    refreshStatus();
}

void BrowserExtensionSection::refreshStatus() {
    if (chromeRow_ != nullptr) {
        const QString chromeApp = detectGoogleChromeApp();
        chromeRow_->setDetail(chromeApp.isEmpty() ? tr("Not found") : tr("Detected"));
    }
    const QString manifest =
        QDir(chromeNativeManifestDir())
            .filePath(QString::fromLatin1(services::kNativeHostName) + QStringLiteral(".json"));
    const QString wrapperPath = nativeHostWrapperPath();
    const QFileInfo wrapperInfo(wrapperPath);
    if (!QFileInfo::exists(manifest) || !wrapperInfo.exists()) {
        if (statusRow_ != nullptr) statusRow_->setDetail(tr("Not installed"));
        return;
    }
    if (!wrapperInfo.isExecutable()) {
        if (statusRow_ != nullptr) statusRow_->setDetail(tr("Helper script is not executable"));
        return;
    }
    const QString targetExe = extractWrapperExecutable(wrapperPath);
    const QFileInfo targetInfo(targetExe);
    if (targetExe.isEmpty() || !targetInfo.exists() || !targetInfo.isExecutable()) {
        if (statusRow_ != nullptr) {
            statusRow_->setDetail(tr("Helper points to a missing Tide app — reinstall it"));
        }
        return;
    }
    if (statusRow_ != nullptr) statusRow_->setDetail(tr("Installed and ready"));
}

bool BrowserExtensionSection::installHelper(QString* error) {
    const QString exePath = QCoreApplication::applicationFilePath();
    if (exePath.isEmpty() || !QFileInfo::exists(exePath)) {
        if (error != nullptr) *error = tr("Could not locate the Tide executable.");
        return false;
    }

    const QString wrapperPath = nativeHostWrapperPath();
    const QString wrapperDir = QFileInfo(wrapperPath).absolutePath();
    if (!QDir().mkpath(wrapperDir)) {
        if (error != nullptr) *error = tr("Could not create %1").arg(wrapperDir);
        return false;
    }

    QFile wrapper(wrapperPath);
    if (!wrapper.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (error != nullptr) *error = tr("Could not write %1").arg(wrapperPath);
        return false;
    }
    QString escapedExe = exePath;
    escapedExe.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    const QByteArray script =
        QByteArray("#!/bin/sh\nexec '") + escapedExe.toUtf8() + "' --native-host \"$@\"\n";
    wrapper.write(script);
    wrapper.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                           | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                           | QFileDevice::ReadOther | QFileDevice::ExeOther);
    wrapper.close();

    QJsonObject manifest{
        {QStringLiteral("name"), QString::fromLatin1(services::kNativeHostName)},
        {QStringLiteral("description"), QStringLiteral("Tide RSS Reader Native Messaging Host")},
        {QStringLiteral("path"), wrapperPath},
        {QStringLiteral("type"), QStringLiteral("stdio")},
        {QStringLiteral("allowed_origins"),
         QJsonArray{QStringLiteral("chrome-extension://%1/")
                        .arg(QString::fromLatin1(services::kChromeExtensionId))}},
    };
    const QByteArray json = QJsonDocument(manifest).toJson(QJsonDocument::Indented) + '\n';
    const QString fileName =
        QString::fromLatin1(services::kNativeHostName) + QStringLiteral(".json");

    bool wroteAny = false;
    const QString chromeDir = chromeNativeManifestDir();
    for (const QString& dir : allChromiumManifestDirs()) {
        if (dir != chromeDir && !QDir(QFileInfo(dir).absolutePath()).exists()) continue;
        if (!QDir().mkpath(dir)) continue;
        QFile out(QDir(dir).filePath(fileName));
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) continue;
        if (out.write(json) == json.size()) wroteAny = true;
        out.close();
    }
    if (!wroteAny) {
        if (error != nullptr) *error = tr("Could not write Chrome native messaging manifest.");
        return false;
    }
    return true;
}

void BrowserExtensionSection::uninstallHelper() {
    QFile::remove(nativeHostWrapperPath());
    const QString fileName =
        QString::fromLatin1(services::kNativeHostName) + QStringLiteral(".json");
    for (const QString& dir : allChromiumManifestDirs()) {
        QFile::remove(QDir(dir).filePath(fileName));
    }
}

QString BrowserExtensionSection::extensionFolderPath() const {
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        QDir(appDir).filePath(QStringLiteral("../Resources/chrome-extension")),
        QDir(appDir).filePath(QStringLiteral("../share/tide/chrome-extension")),
        QDir(appDir).filePath(QStringLiteral("chrome-extension")),
        QDir(appDir).filePath(QStringLiteral("../../../extensions/tide-chrome")),
    };
    for (const QString& path : candidates) {
        if (QDir(path).exists()) return QFileInfo(path).canonicalFilePath();
    }
    return {};
}

QString BrowserExtensionSection::extensionIconPath() const {
    const QString dir = extensionFolderPath();
    if (!dir.isEmpty()) {
        const QString png = QDir(dir).filePath(QStringLiteral("icons/icon-128.png"));
        if (QFileInfo::exists(png)) return png;
    }
    const QString appDir = QCoreApplication::applicationDirPath();
    const QString icns = QDir(appDir).filePath(QStringLiteral("../Resources/Tide.icns"));
    if (QFileInfo::exists(icns)) return icns;
    return {};
}

// ---- IntegrationsSection

IntegrationsSection::IntegrationsSection(const AppContext& context, QWidget* parent)
    : SettingsColumn(tr("Integrations"), tr("Settings"), context.theme, parent),
      outbox_(context.outbox) {
    buildTargets();
    buildForm(context.theme);
    buildFailed();
    resetForm();
    if (outbox_ == nullptr) {
        save_->setEnabled(false);
        return;
    }
    connect(outbox_, &services::OutboxWorker::targetsChanged, this, [this] {
        refreshTargets();
        refreshFailed();
    });
    connect(outbox_, &services::OutboxWorker::delivered, this, [this] { refreshFailed(); });
    connect(outbox_, &services::OutboxWorker::failedAttempt, this, [this] { refreshFailed(); });
    refreshTargets();
    refreshFailed();
}

void IntegrationsSection::showEvent(QShowEvent* event) {
    SettingsColumn::showEvent(event);
    refreshTargets();
    refreshFailed();
}

void IntegrationsSection::buildTargets() {
    SettingsGroup* group = addGroup(tr("Configured targets"));
    targets_ = itemList("integrations.targets", tr("Integration targets"));
    group->addRow(targets_);
    edit_ = actionButton(tr("Edit"), "integrations.edit");
    delete_ = actionButton(tr("Delete"), "integrations.delete");
    group->addRow(sideBySide({edit_, delete_}));
    connect(targets_, &QListWidget::itemSelectionChanged, this, [this] {
        const bool any = !targets_->selectedItems().isEmpty();
        // Email targets have settings this form does not offer.
        const auto id = any ? targets_->selectedItems().first()->data(Qt::UserRole).toString()
                            : QString();
        const auto found = outbox_ != nullptr ? outbox_->target(id) : std::nullopt;
        edit_->setEnabled(found && found->kind != services::OutboxKind::Email);
        delete_->setEnabled(found.has_value());
    });
    edit_->setEnabled(false);
    delete_->setEnabled(false);
    connect(edit_, &QPushButton::clicked, this, &IntegrationsSection::editSelected);
    connect(delete_, &QPushButton::clicked, this, &IntegrationsSection::deleteSelected);
}

void IntegrationsSection::buildForm(const ThemeManager* theme) {
    form_ = addGroup(tr("Add webhook or Telegram target"));
    name_ = lineEdit("integrations.name", tr("Slack #news"));
    kind_ = choiceBox("integrations.kind", {{QStringLiteral("Slack"), QStringLiteral("slack")},
                                            {QStringLiteral("Discord"), QStringLiteral("discord")},
                                            {QStringLiteral("Teams"), QStringLiteral("teams")},
                                            {tr("Webhook"), QStringLiteral("webhook")},
                                            {QStringLiteral("Telegram"),
                                             QStringLiteral("telegram")}});
    secret_ = lineEdit("integrations.secret", {}, true);
    signingKey_ = lineEdit("integrations.signingKey", {}, true);
    chat_ = lineEdit("integrations.chat", tr("-1001234567890"));
    removeKey_ = new Switch(theme);
    removeKey_->setObjectName(QStringLiteral("integrations.removeKey"));
    localhost_ = new Switch(theme);
    localhost_->setObjectName(QStringLiteral("integrations.localhost"));

    form_->addRow(tr("Name"), {}, name_);
    form_->addRow(tr("Type"), {}, kind_);
    secretRow_ = form_->addRow(tr("Webhook URL"), tr("Kept in the Keychain."), secret_);
    signingRow_ = form_->addRow(tr("Signing key"),
                                tr("Optional. Signs each message with HMAC-SHA256."), signingKey_);
    removeKeyRow_ = form_->addRow(tr("Stop signing"), tr("Deletes the saved key."), removeKey_);
    chatRow_ = form_->addRow(tr("Chat ID"), {}, chat_);
    localhostRow_ = form_->addRow(
        tr("Allow this computer and local network"),
        tr("Also needs \"Allow feeds on the local network\" to be on."), localhost_);

    save_ = actionButton(tr("Save target"), "integrations.save");
    cancel_ = actionButton(tr("Cancel"), "integrations.cancel");
    form_->addRow(sideBySide({save_, cancel_}));
    status_ = mutedLabel({});
    status_->setObjectName(QStringLiteral("integrations.status"));
    form_->addRow(status_);

    connect(kind_, &QComboBox::currentIndexChanged, this, [this] { updateForm(); });
    connect(save_, &QPushButton::clicked, this, &IntegrationsSection::save);
    connect(cancel_, &QPushButton::clicked, this, [this] {
        status_->clear();
        resetForm();
    });
}

void IntegrationsSection::buildFailed() {
    SettingsGroup* group = addGroup(tr("Failed deliveries"));
    failed_ = itemList("integrations.failed", tr("Failed deliveries"));
    group->addRow(failed_);
    retry_ = actionButton(tr("Retry"), "integrations.retry");
    discard_ = actionButton(tr("Discard"), "integrations.discard");
    group->addRow(sideBySide({retry_, discard_}));
    retry_->setEnabled(false);
    discard_->setEnabled(false);
    connect(failed_, &QListWidget::itemSelectionChanged, this, [this] {
        const bool any = !failed_->selectedItems().isEmpty();
        retry_->setEnabled(any);
        discard_->setEnabled(any);
    });
    connect(retry_, &QPushButton::clicked, this, [this] {
        const qint64 id = selectedId(failed_);
        if (outbox_ == nullptr || id <= 0) return;
        outbox_->retryDead(id).then(this, [this](bool) { refreshFailed(); });
    });
    connect(discard_, &QPushButton::clicked, this, [this] {
        const qint64 id = selectedId(failed_);
        if (outbox_ == nullptr || id <= 0) return;
        outbox_->discardDead(id).then(this, [this](bool) { refreshFailed(); });
    });
}

void IntegrationsSection::refreshTargets() {
    if (outbox_ == nullptr) return;
    const QString selected = targets_->selectedItems().isEmpty()
                                 ? QString()
                                 : targets_->selectedItems().first()->data(Qt::UserRole).toString();
    targets_->clear();
    for (const services::OutboxTarget& t : outbox_->targets()) {
        const QString host = outbox_->redactedHost(t.id);
        auto* item = new QListWidgetItem(
            QStringLiteral("%1 (%2)\n%3")
                .arg(t.name, services::outboxKindName(t.kind),
                     host.isEmpty() ? tr("Nothing saved in the Keychain") : host),
            targets_);
        item->setData(Qt::UserRole, t.id);
        if (t.id == selected) targets_->setCurrentItem(item);
    }
}

void IntegrationsSection::refreshFailed() {
    if (outbox_ == nullptr) return;
    outbox_->deadLetters().then(this, [this](const QVector<storage::OutboxRow>& rows) {
        const qint64 selected = selectedId(failed_);
        failed_->clear();
        for (const storage::OutboxRow& row : rows) {
            const auto target = outbox_->target(row.targetKey);
            const QString title = QJsonDocument::fromJson(row.payloadJson.toUtf8())
                                      .object()
                                      .value(QLatin1String("article"))
                                      .toObject()
                                      .value(QLatin1String("title"))
                                      .toString();
            auto* item = new QListWidgetItem(
                tr("%1: %2\n%3 (attempts: %4)")
                    .arg(target ? target->name : row.targetKey,
                         title.isEmpty() ? tr("Untitled") : title.simplified(), row.lastError)
                    .arg(row.attempts),
                failed_);
            item->setData(Qt::UserRole, row.id);
            if (row.id == selected) failed_->setCurrentItem(item);
        }
    });
}

// Shows the fields the chosen type has.
void IntegrationsSection::updateForm() {
    const QString kind = kind_->currentData().toString();
    const bool telegram = kind == QLatin1String("telegram");
    const bool webhook = kind == QLatin1String("webhook");
    const bool editing = !editingId_.isEmpty();
    const bool signs = editing && outbox_ != nullptr && outbox_->hasSigningKey(editingId_);

    const QString label = telegram ? tr("Bot token") : tr("Webhook URL");
    secretRow_->setTitle(label);
    secret_->setAccessibleName(label);
    secret_->setPlaceholderText(editing ? tr("Leave empty to keep the saved one")
                                : telegram ? tr("123456:ABC…")
                                           : QStringLiteral("https://"));
    signingKey_->setPlaceholderText(signs ? tr("Leave empty to keep the saved one")
                                          : tr("None"));
    signingRow_->setVisible(webhook);
    removeKeyRow_->setVisible(webhook && signs);
    chatRow_->setVisible(telegram);
    localhostRow_->setVisible(!telegram);
}

void IntegrationsSection::resetForm() {
    editingId_.clear();
    name_->clear();
    secret_->clear();
    signingKey_->clear();
    chat_->clear();
    removeKey_->setChecked(false);
    localhost_->setChecked(false);
    kind_->setEnabled(true);
    kind_->setCurrentIndex(0);
    save_->setText(tr("Save target"));
    cancel_->setVisible(false);
    updateForm();
}

void IntegrationsSection::editSelected() {
    if (outbox_ == nullptr || targets_->selectedItems().isEmpty()) return;
    const auto found =
        outbox_->target(targets_->selectedItems().first()->data(Qt::UserRole).toString());
    if (!found) return;
    resetForm();
    editingId_ = found->id;
    name_->setText(found->name);
    kind_->setCurrentIndex(kind_->findData(services::outboxKindName(found->kind)));
    // The saved secret belongs to this type.
    kind_->setEnabled(false);
    chat_->setText(found->telegramChatId);
    localhost_->setChecked(found->allowLocalhost);
    save_->setText(tr("Save changes"));
    cancel_->setVisible(true);
    status_->clear();
    updateForm();
}

void IntegrationsSection::deleteSelected() {
    if (outbox_ == nullptr || targets_->selectedItems().isEmpty()) return;
    const QString id = targets_->selectedItems().first()->data(Qt::UserRole).toString();
    const auto found = outbox_->target(id);
    if (!found) return;
    if (!confirmed(this, tr("Delete integration"),
                   tr("Delete \"%1\"? Its saved address and keys and its undelivered messages "
                      "are removed.")
                       .arg(found->name),
                   tr("Delete"))) {
        return;
    }
    if (editingId_ == id) resetForm();
    outbox_->removeTarget(id).then(this, [this](bool ok) {
        status_->setText(ok ? tr("Target deleted.")
                            : tr("Target deleted, but its messages could not be removed."));
        refreshFailed();
    });
}

void IntegrationsSection::save() {
    if (outbox_ == nullptr) return;
    const auto kind = services::outboxKindFromName(kind_->currentData().toString());
    if (!kind) return;
    const QString name = name_->text().trimmed();
    if (name.isEmpty()) {
        status_->setText(tr("Give the target a name."));
        return;
    }
    services::OutboxTarget t;
    if (!editingId_.isEmpty()) {
        const auto existing = outbox_->target(editingId_);
        if (existing) t = *existing;
    }
    // The id stays through a rename: rules and queued messages refer to it.
    t.id = editingId_.isEmpty() ? outbox_->newTargetId(name) : editingId_;
    t.name = name;
    t.kind = *kind;
    const bool telegram = *kind == services::OutboxKind::Telegram;
    t.telegramChatId = telegram ? chat_->text().trimmed() : QString();
    t.allowLocalhost = !telegram && localhost_->isChecked();

    services::OutboxTargetSecrets s;
    (telegram ? s.telegramToken : s.url) = secret_->text().trimmed();
    if (*kind == services::OutboxKind::Webhook) {
        s.signingKey = signingKey_->text();
        s.removeSigningKey = removeKey_->isChecked();
    }
    QString error;
    if (!outbox_->saveTarget(t, s, &error)) {
        status_->setText(error);
        return;
    }
    resetForm();
    status_->setText(tr("Target saved."));
}

// ---- PublishingSection

PublishingSection::PublishingSection(const AppContext& context, QWidget* parent)
    : SettingsColumn(tr("Publishing"), tr("Settings"), context.theme, parent),
      publish_(context.publish),
      sources_(std::make_unique<services::PublishSources>()),
      known_(std::make_unique<QVector<storage::PublishTarget>>()) {
    buildTargets();
    buildForm(context.theme);
    resetForm();
    if (publish_ == nullptr) {
        save_->setEnabled(false);
        return;
    }
    connect(publish_, &services::PublishService::published, this, [this] { listTargets(); });
    refresh();
}

PublishingSection::~PublishingSection() = default;

void PublishingSection::showEvent(QShowEvent* event) {
    SettingsColumn::showEvent(event);
    refresh();
}

void PublishingSection::buildTargets() {
    SettingsGroup* group = addGroup(tr("Published folders"));
    targets_ = itemList("publishing.targets", tr("Publish targets"));
    group->addRow(targets_);
    edit_ = actionButton(tr("Edit"), "publishing.edit");
    publishNow_ = actionButton(tr("Publish now"), "publishing.publishNow");
    delete_ = actionButton(tr("Delete"), "publishing.delete");
    group->addRow(sideBySide({edit_, publishNow_, delete_}));
    for (QPushButton* button : {edit_, publishNow_, delete_}) button->setEnabled(false);
    connect(targets_, &QListWidget::itemSelectionChanged, this, [this] {
        const bool any = selected() != nullptr;
        for (QPushButton* button : {edit_, publishNow_, delete_}) button->setEnabled(any);
    });
    connect(edit_, &QPushButton::clicked, this, &PublishingSection::editSelected);
    connect(publishNow_, &QPushButton::clicked, this, &PublishingSection::publishSelected);
    connect(delete_, &QPushButton::clicked, this, &PublishingSection::deleteSelected);
}

void PublishingSection::buildForm(const ThemeManager* theme) {
    using Source = storage::PublishTarget::Source;
    using Refresh = storage::PublishTarget::Refresh;
    form_ = addGroup(tr("Static RSS, JSON Feed & HTML"));
    name_ = lineEdit("publishing.name", tr("My reading list"));
    source_ = choiceBox("publishing.source",
                        {{tr("All articles"), static_cast<int>(Source::All)},
                         {tr("A folder"), static_cast<int>(Source::Folder)},
                         {tr("A tag"), static_cast<int>(Source::Tag)},
                         {tr("A saved search"), static_cast<int>(Source::SavedSearch)}});
    item_ = choiceBox("publishing.item", {});
    item_->setMaximumWidth(220);
    folder_ = lineEdit("publishing.folder", tr("/path/to/folder"));
    folder_->setMinimumWidth(130);
    folder_->setAccessibleName(tr("Output folder"));
    QPushButton* choose = actionButton(tr("Choose…"), "publishing.choose");
    auto* picker = new QWidget;
    auto* pickerLayout = new QHBoxLayout(picker);
    pickerLayout->setContentsMargins(0, 0, 0, 0);
    pickerLayout->addWidget(folder_, 1);
    pickerLayout->addWidget(choose);
    format_ = choiceBox("publishing.format", {{tr("RSS and HTML"), QStringLiteral("both")},
                                              {tr("RSS only"), QStringLiteral("rss")},
                                              {tr("HTML only"), QStringLiteral("html")}});
    json_ = new Switch(theme);
    json_->setObjectName(QStringLiteral("publishing.json"));
    mode_ = choiceBox("publishing.mode",
                      {{tr("When new articles arrive"), static_cast<int>(Refresh::OnChange)},
                       {tr("On a timer"), static_cast<int>(Refresh::Timer)},
                       {tr("Only when I ask"), static_cast<int>(Refresh::Manual)}});
    interval_ = choiceBox("publishing.interval", {});
    for (const int minutes : {5, 15, 30, 60, 180, 360, 720, 1440}) {
        interval_->addItem(tr("%1 minutes").arg(minutes), minutes);
    }
    maxItems_ = choiceBox("publishing.max", {});
    for (const int count : {10, 25, 50, 100, 200, 500, 1000, 2000}) {
        maxItems_->addItem(QString::number(count), count);
    }

    form_->addRow(tr("Feed title"), {}, name_);
    form_->addRow(tr("Publish"), {}, source_);
    itemRow_ = form_->addRow(tr("Which one"), {}, item_);
    form_->addRow(tr("Output folder"), {}, picker);
    form_->addRow(tr("Files"), {}, format_);
    form_->addRow(tr("Also write JSON Feed"), {}, json_);
    form_->addRow(tr("Update"), {}, mode_);
    intervalRow_ = form_->addRow(tr("Every"), {}, interval_);
    form_->addRow(tr("Newest articles to include"), {}, maxItems_);
    save_ = actionButton(tr("Save and publish"), "publishing.save");
    cancel_ = actionButton(tr("Cancel"), "publishing.cancel");
    form_->addRow(sideBySide({save_, cancel_}));
    status_ = mutedLabel({});
    status_->setObjectName(QStringLiteral("publishing.status"));
    form_->addRow(status_);

    connect(source_, &QComboBox::currentIndexChanged, this, [this] {
        wantedItem_ = 0;
        fillSourceItems(0);
        updateForm();
    });
    connect(mode_, &QComboBox::currentIndexChanged, this, [this] { updateForm(); });
    connect(choose, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getExistingDirectory(this, tr("Choose output folder"),
                                                               folder_->text());
        if (!path.isEmpty()) folder_->setText(path);
    });
    connect(save_, &QPushButton::clicked, this, &PublishingSection::save);
    connect(cancel_, &QPushButton::clicked, this, [this] {
        status_->clear();
        resetForm();
    });
}

void PublishingSection::refresh() {
    if (publish_ == nullptr) return;
    publish_->sources().then(this, [this](const services::PublishSources& sources) {
        *sources_ = sources;
        const qint64 chosen = item_->currentData().toLongLong();
        fillSourceItems(chosen > 0 ? chosen : wantedItem_);
        listTargets();
    });
}

void PublishingSection::listTargets() {
    if (publish_ == nullptr) return;
    publish_->targets().then(this, [this](const QVector<storage::PublishTarget>& list) {
        using Source = storage::PublishTarget::Source;
        using Refresh = storage::PublishTarget::Refresh;
        const qint64 previous = selectedId(targets_);
        *known_ = list;
        targets_->clear();
        const auto named = [](const QVector<services::PublishSources::Item>& items, qint64 id) {
            for (const auto& entry : items) {
                if (entry.id == id) return entry.name;
            }
            return tr("(deleted)");
        };
        for (const storage::PublishTarget& t : list) {
            QString what = tr("All articles");
            if (t.source == Source::Folder) {
                what = tr("Folder %1").arg(named(sources_->folders, t.sourceId));
            } else if (t.source == Source::Tag) {
                what = tr("Tag %1").arg(named(sources_->tags, t.sourceId));
            } else if (t.source == Source::SavedSearch) {
                what = tr("Search %1").arg(named(sources_->savedSearches, t.sourceId));
            }
            const QString when = t.refresh == Refresh::OnChange ? tr("on new articles")
                                 : t.refresh == Refresh::Timer
                                     ? tr("every %1 minutes").arg(t.intervalMinutes)
                                     : tr("manually");
            QString result = tr("Not published yet");
            if (!t.lastError.isEmpty()) {
                result = tr("Last error: %1").arg(t.lastError);
            } else if (t.lastPublishedAt > 0) {
                result = tr("Published %1")
                             .arg(QLocale().toString(
                                 QDateTime::fromSecsSinceEpoch(t.lastPublishedAt),
                                 QLocale::ShortFormat));
            }
            auto* item = new QListWidgetItem(
                QStringLiteral("%1: %2, %3\n%4\n%5")
                    .arg(t.name, what, when, t.outputDir, result),
                targets_);
            item->setData(Qt::UserRole, t.id);
            if (t.id == previous) targets_->setCurrentItem(item);
        }
    });
}

void PublishingSection::fillSourceItems(qint64 wanted) {
    using Source = storage::PublishTarget::Source;
    const auto source = static_cast<Source>(source_->currentData().toInt());
    const QSignalBlocker blocker(item_);
    item_->clear();
    const QVector<services::PublishSources::Item>* items = nullptr;
    if (source == Source::Folder) items = &sources_->folders;
    if (source == Source::Tag) items = &sources_->tags;
    if (source == Source::SavedSearch) items = &sources_->savedSearches;
    if (items == nullptr) return;
    for (const auto& entry : *items) item_->addItem(entry.name, entry.id);
    if (wanted > 0) item_->setCurrentIndex(item_->findData(wanted));
}

void PublishingSection::updateForm() {
    using Source = storage::PublishTarget::Source;
    using Refresh = storage::PublishTarget::Refresh;
    itemRow_->setVisible(source_->currentData().toInt() != static_cast<int>(Source::All));
    intervalRow_->setVisible(mode_->currentData().toInt() == static_cast<int>(Refresh::Timer));
}

void PublishingSection::resetForm() {
    editingId_ = 0;
    editingEnabled_ = true;
    wantedItem_ = 0;
    name_->clear();
    folder_->clear();
    source_->setCurrentIndex(0);
    format_->setCurrentIndex(0);
    json_->setChecked(false);
    mode_->setCurrentIndex(0);
    interval_->setCurrentIndex(interval_->findData(30));
    maxItems_->setCurrentIndex(maxItems_->findData(100));
    save_->setText(tr("Save and publish"));
    cancel_->setVisible(false);
    fillSourceItems(0);
    updateForm();
}

const storage::PublishTarget* PublishingSection::selected() const {
    const qint64 id = selectedId(targets_);
    for (const storage::PublishTarget& t : std::as_const(*known_)) {
        if (t.id == id) return &t;
    }
    return nullptr;
}

void PublishingSection::editSelected() {
    const storage::PublishTarget* found = selected();
    if (found == nullptr) return;
    const storage::PublishTarget t = *found;
    resetForm();
    editingId_ = t.id;
    editingEnabled_ = t.enabled;
    name_->setText(t.name);
    source_->setCurrentIndex(source_->findData(static_cast<int>(t.source)));
    wantedItem_ = t.sourceId;
    fillSourceItems(t.sourceId);
    folder_->setText(t.outputDir);
    format_->setCurrentIndex(format_->findData(t.rss && t.html ? QStringLiteral("both")
                                               : t.rss         ? QStringLiteral("rss")
                                                               : QStringLiteral("html")));
    json_->setChecked(t.jsonFeed);
    mode_->setCurrentIndex(mode_->findData(static_cast<int>(t.refresh)));
    const auto number = [](const QVariant& value) { return value.toString(); };
    interval_->selectValue(t.intervalMinutes, number);
    maxItems_->selectValue(t.maxItems, number);
    save_->setText(tr("Save changes"));
    cancel_->setVisible(true);
    status_->clear();
    updateForm();
}

void PublishingSection::publishSelected() {
    if (const storage::PublishTarget* t = selected()) publish(t->id);
}

void PublishingSection::publish(qint64 targetId) {
    status_->setText(tr("Publishing..."));
    publish_->publishTarget(targetId).then(this, [this](const services::PublishResult& r) {
        status_->setText(r.ok ? tr("Published %1 item(s).").arg(r.itemCount) : r.error);
        listTargets();
    });
}

void PublishingSection::deleteSelected() {
    const storage::PublishTarget* found = selected();
    if (found == nullptr) return;
    const qint64 id = found->id;
    if (!confirmed(this, tr("Delete publish target"),
                   tr("Stop publishing \"%1\"? The files already written stay in the folder.")
                       .arg(found->name),
                   tr("Delete"))) {
        return;
    }
    if (editingId_ == id) resetForm();
    publish_->removeTarget(id).then(this, [this](bool ok) {
        status_->setText(ok ? tr("Publish target deleted.")
                            : tr("Could not delete the publish target."));
        listTargets();
    });
}

void PublishingSection::save() {
    using Source = storage::PublishTarget::Source;
    if (publish_ == nullptr) return;
    storage::PublishTarget t;
    t.id = editingId_;
    t.enabled = editingEnabled_;
    t.name = name_->text().trimmed();
    t.source = static_cast<Source>(source_->currentData().toInt());
    t.sourceId = t.source == Source::All ? 0 : item_->currentData().toLongLong();
    t.outputDir = folder_->text().trimmed();
    const QString format = format_->currentData().toString();
    t.rss = format != QLatin1String("html");
    t.html = format != QLatin1String("rss");
    t.jsonFeed = json_->isChecked();
    t.refresh = static_cast<storage::PublishTarget::Refresh>(mode_->currentData().toInt());
    t.intervalMinutes = interval_->currentData().toInt();
    t.maxItems = maxItems_->currentData().toInt();

    QString problem;
    if (t.name.isEmpty()) {
        problem = tr("Give the feed a title.");
    } else if (std::any_of(known_->cbegin(), known_->cend(), [&t](const auto& other) {
                   return other.id != t.id && other.name.compare(t.name, Qt::CaseInsensitive) == 0;
               })) {
        problem = tr("Another target already has this title.");
    } else if (t.source != Source::All && t.sourceId <= 0) {
        problem = tr("Choose which folder, tag or saved search to publish.");
    } else {
        services::PublishService::isSafeOutputDir(t.outputDir, &problem);
    }
    if (!problem.isEmpty()) {
        status_->setText(problem);
        return;
    }

    // Until the reply, a second press would add the target twice.
    save_->setEnabled(false);
    const auto saved = [this](qint64 id) {
        save_->setEnabled(true);
        if (id <= 0) {
            status_->setText(tr("Could not save the publish target."));
            return;
        }
        resetForm();
        publish(id);
    };
    if (t.id > 0) {
        publish_->updateTarget(t).then(this,
                                       [saved, id = t.id](bool ok) { saved(ok ? id : 0); });
    } else {
        publish_->addTarget(t).then(this, saved);
    }
}

}  // namespace tide::ui
