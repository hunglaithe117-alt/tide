// Tide entry point.
//
// Startup order matters: arguments, then logging, then the single-instance lock, and only then
// anything that touches the database. Database::open() may migrate and enables WAL, so only the
// process holding <dataDir>/tide.lock may call it; that is why the lock is taken before runSmoke(),
// --import-opml, --mcp, or the GUI window.
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QIcon>
#include <QJsonObject>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTextStream>

#include <memory>
#include <optional>

#include "app/app_controller.h"
#include "core/log.h"
#include "services/mcp_server.h"
#include "services/native_host.h"
#include "services/opml_cli.h"
#include "services/settings_store.h"
#include "services/single_instance.h"
#include "storage/migration_runner.h"
#include "storage/schema_bootstrap.h"
#include "storage/storage_engine.h"
#include "ui/shell/main_window.h"

namespace {

constexpr const char* kLogLevelOption = "--log-level=";
constexpr const char* kImportOpmlOption = "--import-opml=";
constexpr const char* kSmokeImportOption = "--smoke-import=";

#ifdef NDEBUG
constexpr bool kDebugBuild = false;
#else
constexpr bool kDebugBuild = true;
#endif

struct Options {
    bool smoke = false;
    bool smokeImport = false;
    bool mcp = false;
    bool nativeHost = false;
    QString importOpmlPath;
    std::optional<tide::core::LogLevel> logLevel;
    QString argument;  // A tide:// URL, an .opml path, or empty.
};

int fail(const QString& message) {
    QTextStream(stderr) << "tide_app: " << message << '\n';
    return 1;
}

bool parseArguments(const QStringList& arguments, Options* options, QString* error) {
    const QString logLevelOption = QString::fromLatin1(kLogLevelOption);
    const QString importOpmlOption = QString::fromLatin1(kImportOpmlOption);
    const QString smokeImportOption = QString::fromLatin1(kSmokeImportOption);
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        const QString& argument = arguments[i];
        if (argument == QLatin1String("--smoke")) {
            options->smoke = true;
            continue;
        }
        if (argument == QLatin1String("--mcp")) {
            options->mcp = true;
            continue;
        }
        if (argument == QLatin1String("--native-host")) {
            options->nativeHost = true;
            continue;
        }
        if (argument == QLatin1String("--smoke-import")) {
            options->smokeImport = true;
            // Support both `--import-opml <path> --smoke-import` and `--smoke-import <path>`.
            if (i + 1 < arguments.size() && !arguments[i + 1].startsWith(QLatin1String("-"))) {
                options->importOpmlPath = arguments[++i];
            }
            continue;
        }
        if (argument.startsWith(smokeImportOption)) {
            options->smokeImport = true;
            options->importOpmlPath = argument.mid(smokeImportOption.size());
            continue;
        }
        if (argument == QLatin1String("--import-opml")) {
            if (i + 1 >= arguments.size()) {
                *error = QStringLiteral("--import-opml requires a file path");
                return false;
            }
            options->importOpmlPath = arguments[++i];
            continue;
        }
        if (argument.startsWith(importOpmlOption)) {
            options->importOpmlPath = argument.mid(importOpmlOption.size());
            continue;
        }
        if (argument.startsWith(logLevelOption)) {
            bool ok = false;
            const tide::core::LogLevel level =
                tide::core::Logger::parseLevel(argument.mid(logLevelOption.size()), &ok);
            if (!ok) {
                *error = QStringLiteral("unknown log level in '%1'").arg(argument);
                return false;
            }
            options->logLevel = level;
            continue;
        }
        // Finder appends the process serial number on some macOS versions.
        if (argument.startsWith(QLatin1String("-psn_"))) continue;
        if (argument.startsWith(QLatin1String("--"))) {
            *error = QStringLiteral("unknown option '%1'").arg(argument);
            return false;
        }
        if (!options->argument.isEmpty()) {
            *error = QStringLiteral("more than one launch argument ('%1')").arg(argument);
            return false;
        }
        options->argument = argument;
    }
    if (options->smokeImport && options->importOpmlPath.isEmpty()) {
        *error = QStringLiteral("--smoke-import requires an OPML file path");
        return false;
    }
    return true;
}

bool isHeadlessInvocation(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const QLatin1String arg(argv[i]);
        const QString argStr = QString::fromLocal8Bit(argv[i]);
        if (arg == QLatin1String("--smoke") || arg == QLatin1String("--mcp")
            || arg == QLatin1String("--native-host")
            || arg == QLatin1String("--import-opml") || arg == QLatin1String("--smoke-import")
            || argStr.startsWith(QLatin1String(kImportOpmlOption))
            || argStr.startsWith(QLatin1String(kSmokeImportOption))) {
            return true;
        }
    }
    return false;
}

tide::core::LogLevel resolveLevel(const Options& options, QString* warning) {
    if (options.logLevel.has_value()) return *options.logLevel;

    const QString fromEnvironment = qEnvironmentVariable("TIDE_LOG_LEVEL").trimmed();
    if (!fromEnvironment.isEmpty()) {
        bool ok = false;
        const tide::core::LogLevel level = tide::core::Logger::parseLevel(fromEnvironment, &ok);
        if (ok) return level;
        *warning = QStringLiteral("TIDE_LOG_LEVEL is not a level name; using the default");
    }

#ifndef NDEBUG
    return tide::core::LogLevel::Debug;
#else
    return tide::core::LogLevel::Info;
#endif
}

QString dataDirectory(bool smoke) {
    const QString fromEnvironment = QString::fromLocal8Bit(qgetenv("TIDE_DATA_DIR"));
    if (!fromEnvironment.isEmpty()) return fromEnvironment;
    if (smoke) return {};  // --smoke is only meaningful against an explicit data directory.
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
}

QString jsonEscape(const QString& value) {
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return escaped;
}

int runSmoke(const QString& dataDir) {
    const auto log = tide::core::Logger::get("db");

    const tide::storage::SmokeProbeResult result = tide::storage::runSmokeProbe(dataDir);
    if (!result.error.isEmpty()) {
        log->error("smoke: startup probe failed: {}", result.error.toStdString());
        return fail(result.error);
    }

    log->info("smoke: opened {} at schema version {}", result.dbPath.toStdString(),
              result.schemaVersion.toStdString());

    // --smoke prints exactly one line on stdout, nothing else.
    QTextStream(stdout) << "{\"smoke\":\"ok\",\"schema_version\":\""
                        << jsonEscape(result.schemaVersion) << "\",\"db\":\""
                        << jsonEscape(result.dbPath) << "\"}\n";
    return 0;
}

int runImportOpml(const QString& dataDir, const QString& path) {
    if (!QDir().mkpath(dataDir)) return fail(QStringLiteral("cannot create data directory"));
    const QString dbPath = QDir(dataDir).filePath(QStringLiteral("tide.db"));
    {
        tide::storage::StorageError err;
        auto db = tide::storage::openMigrated(dbPath, &err);
        if (!db) return fail(err.message);
        if (auto closeErr = db->close()) return fail(closeErr->message);
    }
    tide::storage::StorageEngine engine(dbPath);
    if (auto err = engine.start()) return fail(err->message);
    const tide::services::OpmlCliResult res =
        tide::services::importOpmlFromCommandLine(engine, path);
    engine.close();
    QTextStream(stdout) << res.json << '\n';
    return res.exitCode;
}

int runMcp(const QString& dataDir) {
    if (!QDir().mkpath(dataDir)) return fail(QStringLiteral("cannot create data directory"));
    const QString dbPath = QDir(dataDir).filePath(QStringLiteral("tide.db"));
    {
        tide::storage::StorageError err;
        auto db = tide::storage::openMigrated(dbPath, &err);
        if (!db) return fail(err.message);
        if (auto closeErr = db->close()) return fail(closeErr->message);
    }
    tide::storage::StorageEngine engine(dbPath);
    if (auto err = engine.start()) return fail(err->message);
    tide::services::SettingsStore settings(engine);
    settings.load();
    tide::services::McpServer mcp(engine, settings);
    const int code = mcp.runStdio();
    engine.close();
    return code;
}

int runNativeHostDirect(const QString& dataDir) {
    if (!QDir().mkpath(dataDir)) return fail(QStringLiteral("cannot create data directory"));
    const QString dbPath = QDir(dataDir).filePath(QStringLiteral("tide.db"));
    {
        tide::storage::StorageError err;
        auto db = tide::storage::openMigrated(dbPath, &err);
        if (!db) return fail(err.message);
        if (auto closeErr = db->close()) return fail(closeErr->message);
    }
    tide::storage::StorageEngine engine(dbPath);
    if (auto err = engine.start()) return fail(err->message);
    tide::services::NativeHostHandler handler(engine, nullptr, QStringLiteral("direct"));
    const int code = tide::services::runNativeHostStdio([&handler](const QJsonObject& request) {
        QEventLoop loop;
        QFutureWatcher<QJsonObject> watcher;
        QJsonObject reply;
        QObject::connect(&watcher, &QFutureWatcher<QJsonObject>::finished, &loop, [&] {
            reply = watcher.result();
            loop.quit();
        });
        watcher.setFuture(handler.handleRequest(request));
        loop.exec();
        return reply;
    });
    engine.close();
    return code;
}

int run(const Options& options, const std::shared_ptr<spdlog::logger>& log, bool headless,
        tide::app::OpenRequestFilter& openRequests) {
    const bool requireExplicitDir = options.smoke || options.smokeImport;
    const QString dataDir = dataDirectory(requireExplicitDir);
    if (dataDir.isEmpty()) {
        return fail(options.smokeImport
                        ? QStringLiteral("--smoke-import requires TIDE_DATA_DIR")
                        : QStringLiteral("--smoke requires TIDE_DATA_DIR"));
    }

    tide::services::SingleInstanceGuard guard(dataDir);
    const tide::services::SingleInstanceGuard::Acquisition acquisition = guard.acquire();
    if (acquisition == tide::services::SingleInstanceGuard::Acquisition::Secondary) {
        if (options.nativeHost) {
            return tide::services::runNativeHostStdio([&guard](const QJsonObject& request) {
                QJsonObject response;
                QString rpcErr;
                if (!guard.sendRpc(request, &response, &rpcErr)) {
                    return QJsonObject{
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("error"), rpcErr},
                    };
                }
                return response;
            });
        }
        const bool forwarded = guard.forward(options.argument);
        log->info("another Tide instance owns {}; launch argument forwarded (delivered={})",
                  dataDir.toStdString(), forwarded);
        return 0;
    }
    if (acquisition == tide::services::SingleInstanceGuard::Acquisition::Failed) {
        return fail(QStringLiteral("cannot take the single-instance lock in '%1'").arg(dataDir));
    }

    if (options.smoke) {
        const int code = runSmoke(dataDir);
        guard.release();
        return code;
    }
    if (!options.importOpmlPath.isEmpty()) {
        const int code = runImportOpml(dataDir, options.importOpmlPath);
        guard.release();
        return code;
    }
    if (options.mcp) {
        const int code = runMcp(dataDir);
        guard.release();
        return code;
    }
    if (options.nativeHost) {
        const int code = runNativeHostDirect(dataDir);
        guard.release();
        return code;
    }

    if (headless) {
        guard.release();
        return fail(QStringLiteral("GUI mode requires QApplication"));
    }

    tide::app::AppController controller(dataDir);
    QString err;
    if (!controller.start(&err)) {
        guard.release();
        return fail(err);
    }

    guard.setRouter(&controller);
    guard.setRpcHandler(
        [&controller](const QJsonObject& request, tide::services::SingleInstanceGuard::RpcRespond respond) {
            controller.handleNativeRpc(request, std::move(respond));
        });
    controller.mainWindow()->show();
    if (!options.argument.isEmpty()) guard.deliver(options.argument);
    // Files and links opened from Finder take the same path as a launch argument.
    openRequests.setHandler([&guard](const QString& argument) { guard.deliver(argument); });

    const int code = QCoreApplication::exec();
    openRequests.setHandler({});
    guard.setRpcHandler({});
    guard.setRouter(nullptr);
    controller.stop();
    guard.release();
    return code;
}

}  // namespace

int main(int argc, char** argv) {
    const bool headless = isHeadlessInvocation(argc, argv);
    std::unique_ptr<QCoreApplication> app;
    if (headless) {
        app = std::make_unique<QCoreApplication>(argc, argv);
    } else {
        app = std::make_unique<QApplication>(argc, argv);
    }
    // Installed this early so that the request that launched the app is not missed.
    tide::app::OpenRequestFilter openRequests;
    app->installEventFilter(&openRequests);
    QCoreApplication::setApplicationName(QStringLiteral("Tide"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0"));
    if (!headless) {
#if defined(Q_OS_LINUX)
        QGuiApplication::setDesktopFileName(QStringLiteral("app.tide.reader"));
#endif
        const QString appDir = QCoreApplication::applicationDirPath();
        const QStringList iconCandidates = {
            QDir(appDir).filePath(QStringLiteral("../Resources/chrome-extension/icons/icon-128.png")),
            QDir(appDir).filePath(QStringLiteral("../Resources/Tide.icns")),
            QDir(appDir).filePath(QStringLiteral("../share/icons/hicolor/128x128/apps/app.tide.reader.png")),
            QDir(appDir).filePath(QStringLiteral("../share/tide/chrome-extension/icons/icon-128.png")),
            QDir(appDir).filePath(QStringLiteral("../../../extensions/tide-chrome/icons/icon-128.png")),
            QDir(appDir).filePath(QStringLiteral("../../../resources/icons/Tide.icns")),
            QDir(appDir).filePath(QStringLiteral("extensions/tide-chrome/icons/icon-128.png")),
        };
        for (const QString& iconPath : iconCandidates) {
            if (!QFileInfo::exists(iconPath)) continue;
            const QIcon icon(iconPath);
            if (!icon.isNull()) {
                QApplication::setWindowIcon(icon);
                break;
            }
        }
    }

    Options options;
    QString error;
    if (!parseArguments(QCoreApplication::arguments().mid(1), &options, &error)) return fail(error);

    QString levelWarning;
    tide::core::LogConfig logConfig;
    const bool silentStdioProtocol = options.nativeHost || options.mcp;
    if (silentStdioProtocol && !options.logLevel.has_value()) {
        logConfig.level = tide::core::LogLevel::Off;
    } else {
        logConfig.level = resolveLevel(options, &levelWarning);
    }
    logConfig.toFile = !options.smoke && !options.smokeImport && !options.mcp && !options.nativeHost;
    logConfig.toStderr = kDebugBuild && !options.mcp && !options.smokeImport && !options.nativeHost;
    if (!tide::core::Logger::init(logConfig, &error)) {
        QTextStream(stderr) << "tide_app: logging: " << error << '\n';
    }

    const auto log = tide::core::Logger::get("app");
    if (!levelWarning.isEmpty()) log->warn("{}", levelWarning.toStdString());
    const QString logTarget =
        logConfig.toFile ? tide::core::Logger::defaultLogFile() : QStringLiteral("<no file sink>");
    log->info("Tide {} starting (pid {}, log {})",
              QCoreApplication::applicationVersion().toStdString(),
              QCoreApplication::applicationPid(), logTarget.toStdString());

    const int code = run(options, log, headless, openRequests);
    tide::core::Logger::shutdown();
    return code;
}
