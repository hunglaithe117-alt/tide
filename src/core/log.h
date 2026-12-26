// Structured logging with mandatory URL redaction.
//
// Every subsystem logs through a named logger from Logger::get("db") and so on. The rotating file
// sink is ~/Library/Logs/Tide/tide.log (5 MB x 3); Debug builds mirror it to stderr. Nothing is
// logged to stdout, which is reserved for the `--smoke` JSON line.
//
// Never format a URL into a log message yourself: use logUrl(), which redacts it first. A raw URL
// can leak a webhook or password into a log file a user sends to support.
#pragma once

#include <QString>
#include <QUrl>

#include <cstddef>
#include <memory>
#include <string_view>

#include <spdlog/spdlog.h>

namespace tide::core {

// Accepted by `--log-level=`.
enum class LogLevel { Trace, Debug, Info, Warn, Error, Critical, Off };

struct LogConfig {
    QString filePath;                   // Empty => defaultLogFile().
    bool toFile = true;
    bool toStderr = false;              // Debug builds mirror the file sink.
    LogLevel level = LogLevel::Info;
    std::size_t maxFileBytes = 5U * 1024U * 1024U;
    std::size_t maxBackups = 3;
};

class Logger {
public:
    Logger() = delete;

    // Installs the sinks and applies `config.level` to every logger, including ones created
    // later. Returns false with `error` filled when the log file cannot be opened; the stderr
    // fallback is still installed so the failure itself is reportable.
    //
    // Also makes the `app` logger spdlog's default, so a module that writes spdlog::warn()
    // without naming a subsystem still lands in this sink rather than spdlog's stdout one.
    static bool init(const LogConfig& config, QString* error = nullptr);

    // Subsystem names: app, net, parse, db, sched, rules, sync, ai, ui. An unknown name is created
    // on demand rather than rejected.
    static std::shared_ptr<spdlog::logger> get(std::string_view name);

    // Flushes and drops this module's references, then returns spdlog's default logger to a null
    // sink, so no sink and no open file outlives this call. Call sites that still hold a logger
    // keep it (and its sinks) alive; the file is closed when the last reference goes away. A
    // later init() installs fresh sinks, so each record reaches the new file exactly once.
    static void shutdown();

    static LogLevel level();
    static void setLevel(LogLevel level);

    // "trace", "debug", "info", "warn", "error", "critical", "off" — case-insensitive.
    // `ok` is set false, and the value is Info, for anything else.
    static LogLevel parseLevel(const QString& text, bool* ok);

    // ~/Library/Logs/Tide, or the TIDE_LOG_DIR override when that is set. The override lets a test
    // or support run see where the file sink went without touching the real user log.
    static QString defaultLogDirectory();
    static QString defaultLogFile();  // defaultLogDirectory()/tide.log
};

// The only supported way to log a URL. The record reads `<context> url=<redacted>`, with
// userinfo, credential query values and webhook paths removed.
void logUrl(const std::shared_ptr<spdlog::logger>& logger, spdlog::level::level_enum level,
            std::string_view context, const QUrl& url);

// Overload for values held as text (Feed::url, a redirect target). A string that is not an
// absolute URL is logged as `<invalid-url>`: it is not trusted to be safe to print, and a
// caller's mistake must not become an unredacted log line.
void logUrl(const std::shared_ptr<spdlog::logger>& logger, spdlog::level::level_enum level,
            std::string_view context, const QString& url);

}  // namespace tide::core
