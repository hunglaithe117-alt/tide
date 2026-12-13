// 01 §6 sinks, format and level handling. One state object owns the sinks; every named logger
// shares them, so a subsystem switch (`logger->set_level`) never changes where records go.
#include "core/log.h"

#include <QDir>
#include <QFileInfo>

#include <array>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <spdlog/sinks/null_sink.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_sinks.h>

#include "core/log_redact.h"

namespace tide::core {
namespace {

// 01 §6, verbatim: timestamp, level, thread, logger name, message.
constexpr const char* kPattern = "[%Y-%m-%d %H:%M:%S.%e] [%l] [t:%t] [%n] %v";
constexpr const char* kDefaultSubsystem = "app";
constexpr const char* kInvalidUrl = "<invalid-url>";

// 01 §6 subsystem names. They exist from init() on, so a level change reaches every subsystem
// before its first record and `grep '\[net\]'` works on a log that has not seen network traffic.
constexpr std::array<std::string_view, 9> kSubsystems = {
    "app", "net", "parse", "db", "sched", "rules", "sync", "ai", "ui",
};

struct State {
    std::mutex mutex;
    std::vector<spdlog::sink_ptr> sinks;
    std::unordered_map<std::string, std::shared_ptr<spdlog::logger>> loggers;
    LogLevel level = LogLevel::Info;
    bool initialized = false;
};

State& state() {
    static State instance;
    return instance;
}

spdlog::level::level_enum toSpdlog(LogLevel level) {
    switch (level) {
        case LogLevel::Trace: return spdlog::level::trace;
        case LogLevel::Debug: return spdlog::level::debug;
        case LogLevel::Info: return spdlog::level::info;
        case LogLevel::Warn: return spdlog::level::warn;
        case LogLevel::Error: return spdlog::level::err;
        case LogLevel::Critical: return spdlog::level::critical;
        case LogLevel::Off: return spdlog::level::off;
    }
    return spdlog::level::info;
}

std::shared_ptr<spdlog::logger> makeLogger(const std::string& name,
                                           const std::vector<spdlog::sink_ptr>& sinks,
                                           LogLevel level) {
    auto logger = std::make_shared<spdlog::logger>(name, sinks.begin(), sinks.end());
    logger->set_pattern(kPattern);
    logger->set_level(toSpdlog(level));
    // A warning is what a user quotes in a bug report; keep it on disk even if the process is
    // killed before shutdown() flushes.
    logger->flush_on(spdlog::level::warn);
    return logger;
}

void setError(QString* error, const QString& message) {
    if (error != nullptr) *error = message;
}

// The record a URL becomes. Kept out of the logging call so this file's own lines never pass a
// raw URL to a sink (the lint case in test_log_redaction.cpp scans for exactly that).
std::string urlRecord(std::string_view context, const QUrl& url) {
    const bool loggable = url.isValid() && !url.scheme().isEmpty();
    return std::string(context) + " url="
         + (loggable ? redactUrlForLog(url).toStdString() : std::string(kInvalidUrl));
}

}  // namespace

bool Logger::init(const LogConfig& config, QString* error) {
    std::vector<spdlog::sink_ptr> sinks;
    bool opened = true;

    if (config.toFile) {
        const QString path = config.filePath.isEmpty() ? defaultLogFile() : config.filePath;
        const QString directory = QFileInfo(path).absolutePath();
        if (!QDir().mkpath(directory)) {
            opened = false;
            setError(error, QStringLiteral("cannot create log directory '%1'").arg(directory));
        } else {
            try {
                sinks.push_back(std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
                    path.toStdString(), config.maxFileBytes, config.maxBackups));
            } catch (const spdlog::spdlog_ex& failure) {
                opened = false;
                setError(error, QString::fromStdString(failure.what()));
            }
        }
    }
    if (config.toStderr) sinks.push_back(std::make_shared<spdlog::sinks::stderr_sink_mt>());
    if (sinks.empty()) {
        // No file and no requested mirror (or the file failed): stderr keeps startup failures
        // visible instead of dropping them. Still never stdout (01 §4.2).
        sinks.push_back(std::make_shared<spdlog::sinks::stderr_sink_mt>());
    }

    State& current = state();
    std::lock_guard<std::mutex> lock(current.mutex);
    current.sinks = std::move(sinks);
    current.level = config.level;
    current.initialized = true;
    for (std::string_view name : kSubsystems) {
        const auto found = current.loggers.find(std::string(name));
        if (found == current.loggers.end()) {
            current.loggers.emplace(std::string(name),
                                    makeLogger(std::string(name), current.sinks, current.level));
        }
    }
    for (const auto& [name, logger] : current.loggers) {
        // spdlog keeps the pattern on the sinks, so replacing them without reinstalling it here
        // silently reverts a survivor to spdlog's default format (01 §6 mandates kPattern).
        logger->sinks() = current.sinks;
        logger->set_pattern(kPattern);
        logger->set_level(toSpdlog(current.level));
    }

    // Modules that call spdlog::warn() without naming a subsystem (tide_storage, T1.6) write
    // through this logger instead of spdlog's default stdout sink.
    spdlog::set_default_logger(current.loggers.at(std::string(kDefaultSubsystem)));
    // The default logger may have been installed by someone else before this call; whatever it
    // is, records it emits go to the sinks just installed, so it carries the same pattern.
    spdlog::default_logger()->set_pattern(kPattern);

    return opened;
}

std::shared_ptr<spdlog::logger> Logger::get(std::string_view name) {
    State& current = state();
    std::lock_guard<std::mutex> lock(current.mutex);
    const std::string key(name);
    const auto found = current.loggers.find(key);
    if (found != current.loggers.end()) return found->second;

    if (!current.initialized) {
        // Before init(): a unit test or a constructor that logs early must not create a file in
        // the user's home directory. stderr is the harmless default.
        current.sinks.push_back(std::make_shared<spdlog::sinks::stderr_sink_mt>());
        current.initialized = true;
    }
    auto logger = makeLogger(key, current.sinks, current.level);
    current.loggers.emplace(key, logger);
    return logger;
}

void Logger::shutdown() {
    State& current = state();
    std::lock_guard<std::mutex> lock(current.mutex);
    for (const auto& [name, logger] : current.loggers) logger->flush();
    current.loggers.clear();
    current.sinks.clear();
    current.initialized = false;

    // spdlog's registry keeps a reference to the default logger it was handed, so clearing the
    // map above still leaves the `app` logger — and the rotating sink that owns the open file —
    // alive. Dropping the registry first releases those references (the file handle with them);
    // the null default then discards any record between shutdown() and the next init() instead
    // of appending it to the file the next init() is about to replace.
    spdlog::drop_all();
    spdlog::set_default_logger(std::make_shared<spdlog::logger>(
            "null", std::make_shared<spdlog::sinks::null_sink_mt>()));
}

LogLevel Logger::level() {
    State& current = state();
    std::lock_guard<std::mutex> lock(current.mutex);
    return current.level;
}

void Logger::setLevel(LogLevel level) {
    State& current = state();
    std::lock_guard<std::mutex> lock(current.mutex);
    current.level = level;
    for (const auto& [name, logger] : current.loggers) logger->set_level(toSpdlog(level));
}

LogLevel Logger::parseLevel(const QString& text, bool* ok) {
    const QString value = text.trimmed().toLower();
    if (ok != nullptr) *ok = true;
    if (value == QLatin1String("trace")) return LogLevel::Trace;
    if (value == QLatin1String("debug")) return LogLevel::Debug;
    if (value == QLatin1String("info")) return LogLevel::Info;
    if (value == QLatin1String("warn") || value == QLatin1String("warning")) return LogLevel::Warn;
    if (value == QLatin1String("error")) return LogLevel::Error;
    if (value == QLatin1String("critical")) return LogLevel::Critical;
    if (value == QLatin1String("off")) return LogLevel::Off;
    if (ok != nullptr) *ok = false;
    return LogLevel::Info;
}

QString Logger::defaultLogDirectory() {
    // 01 §6 fixes the default path; it is deliberately not QStandardPaths::AppDataLocation.
    // TIDE_LOG_DIR redirects the file sink so a test can prove where the log went — the
    // `--smoke` contract must not write into the real user log.
    const QString override = qEnvironmentVariable("TIDE_LOG_DIR").trimmed();
    if (!override.isEmpty()) return override;
    return QDir(QDir::homePath()).filePath(QStringLiteral("Library/Logs/Tide"));
}

QString Logger::defaultLogFile() {
    return QDir(defaultLogDirectory()).filePath(QStringLiteral("tide.log"));
}

void logUrl(const std::shared_ptr<spdlog::logger>& logger, spdlog::level::level_enum level,
            std::string_view context, const QUrl& url) {
    if (!logger) return;
    const std::string record = urlRecord(context, url);
    logger->log(level, "{}", record);
}

void logUrl(const std::shared_ptr<spdlog::logger>& logger, spdlog::level::level_enum level,
            std::string_view context, const QString& url) {
    logUrl(logger, level, context, QUrl(url));
}

}  // namespace tide::core
