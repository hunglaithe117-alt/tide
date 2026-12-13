// Tide entry point. Implements the `--smoke` startup contract (01 §4.2) and the phase-1
// single-instance hand-off (01 §7).
//
// The order here is the contract: arguments, then logging, then the single-instance lock, and
// only then anything that touches the database. Database::open() may migrate and enables WAL, so
// it is only ever called by the process holding <dataDir>/tide.lock — that is why the guard sits
// in front of runSmoke() rather than inside it.
//
// T4.1 adds AppController and MainWindow; until then this build implements --smoke only.
#include <QCoreApplication>
#include <QFile>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTextStream>

#include <memory>
#include <optional>

#include "core/log.h"
#include "services/single_instance.h"
#include "storage/schema_bootstrap.h"

namespace {

constexpr const char* kMigrationResource = ":/migrations/001_init.sql";
constexpr const char* kLogLevelOption = "--log-level=";

#ifdef NDEBUG
constexpr bool kDebugBuild = false;
#else
constexpr bool kDebugBuild = true;
#endif

struct Options {
    bool smoke = false;
    std::optional<tide::core::LogLevel> logLevel;
    QString argument;  // A tide:// URL, an .opml path, or empty.
};

int fail(const QString& message) {
    QTextStream(stderr) << "tide_app: " << message << '\n';
    return 1;
}

bool parseArguments(const QStringList& arguments, Options* options, QString* error) {
    const QString logLevelOption = QString::fromLatin1(kLogLevelOption);
    for (const QString& argument : arguments) {
        if (argument == QLatin1String("--smoke")) {
            options->smoke = true;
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
    return true;
}

// --log-level= wins, then TIDE_LOG_LEVEL, then the build default (01 §6). `warning` is filled
// when the environment variable was set but unreadable, so it can be reported after init.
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

    QFile migration(QString::fromLatin1(kMigrationResource));
    if (!migration.open(QIODevice::ReadOnly)) {
        log->error("smoke: migration resource {} is missing", kMigrationResource);
        return fail(QStringLiteral("migration resource %1 missing")
                        .arg(QString::fromLatin1(kMigrationResource)));
    }

    const tide::storage::SmokeProbeResult result =
        tide::storage::runSmokeProbe(dataDir, migration.readAll());
    if (!result.error.isEmpty()) {
        log->error("smoke: startup probe failed: {}", result.error.toStdString());
        return fail(result.error);
    }

    log->info("smoke: opened {} at schema version {}", result.dbPath.toStdString(),
              result.schemaVersion.toStdString());

    // 01 §4.2 — exactly one line on stdout, nothing else.
    QTextStream(stdout) << "{\"smoke\":\"ok\",\"schema_version\":\""
                        << jsonEscape(result.schemaVersion) << "\",\"db\":\""
                        << jsonEscape(result.dbPath) << "\"}\n";
    return 0;
}

int run(const Options& options, const std::shared_ptr<spdlog::logger>& log) {
    const QString dataDir = dataDirectory(options.smoke);
    if (dataDir.isEmpty()) {
        return fail(QStringLiteral("--smoke requires TIDE_DATA_DIR"));
    }

    // 01 §7 — the lock is taken before anything can open the database. The smoke path is no
    // exception: it opens and migrates a real file.
    tide::services::SingleInstanceGuard guard(dataDir);
    const tide::services::SingleInstanceGuard::Acquisition acquisition = guard.acquire();
    if (acquisition == tide::services::SingleInstanceGuard::Acquisition::Secondary) {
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
        guard.release();  // 01 §7 — the next launch in a row must not see this run's lock.
        return code;
    }

    // Phase 4 owns the window, the router and the event loop; this build has no primary mode
    // beyond taking the lock and forwarding.
    if (!options.argument.isEmpty()) guard.deliver(options.argument);
    guard.release();
    return fail(QStringLiteral("no mode selected; this build only implements --smoke"));
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("Tide"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0"));

    Options options;
    QString error;
    if (!parseArguments(app.arguments().mid(1), &options, &error)) return fail(error);

    // 01 §6 — logging first, so a guard or database failure is diagnosable.
    QString levelWarning;
    tide::core::LogConfig logConfig;
    logConfig.level = resolveLevel(options, &levelWarning);
    // 01 §4.2 — the `--smoke` contract touches nothing outside TIDE_DATA_DIR, and that includes
    // the rotating log in ~/Library/Logs/Tide. Debug builds still mirror to stderr, so a smoke
    // failure stays reportable.
    logConfig.toFile = !options.smoke;
    logConfig.toStderr = kDebugBuild;
    if (!tide::core::Logger::init(logConfig, &error)) {
        QTextStream(stderr) << "tide_app: logging: " << error << '\n';
    }

    const auto log = tide::core::Logger::get("app");
    if (!levelWarning.isEmpty()) log->warn("{}", levelWarning.toStdString());
    const QString logTarget = logConfig.toFile ? tide::core::Logger::defaultLogFile()
                                               : QStringLiteral("<no file sink>");
    log->info("Tide {} starting (pid {}, log {})",
              QCoreApplication::applicationVersion().toStdString(),
              QCoreApplication::applicationPid(), logTarget.toStdString());

    const int code = run(options, log);
    tide::core::Logger::shutdown();
    return code;
}
