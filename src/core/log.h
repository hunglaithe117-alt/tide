// Structured logging with mandatory URL redaction (01 §6).
//
// Every subsystem logs through a named logger from Logger::get("db") and so on. The rotating
// file sink at ~/Library/Logs/Tide/tide.log (5 MB × 3) is the shipped diagnostic record; Debug
// builds mirror it to stderr. Nothing writes to stdout, because the `--smoke` JSON line is the
// only thing this program prints there (01 §4.2).
//
// A URL never reaches a log record as text: logUrl() runs core::redactUrlForLog() first, and
// the lint case in tests/unit/test_log_redaction.cpp flags call sites that try to format one
// themselves. Wheel reinvention here is the one mistake that leaks a webhook or an IMAP
// password into a file a user will mail to support.
#pragma once

#include <QString>
#include <QUrl>

#include <cstddef>
#include <memory>
#include <string_view>

#include <spdlog/spdlog.h>

namespace tide::core {

// 01 §6 — accepted by `--log-level=` and, in phase 4, by `logging.level`.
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

    // One of the nine 01 §6 subsystem names: app, net, parse, db, sched, rules, sync, ai, ui.
    // An unknown name is created on demand rather than rejected; a new subsystem must not need
    // an edit here first.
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

    // ~/Library/Logs/Tide, or the TIDE_LOG_DIR override when that is set. The override exists so
    // a test (or a support run) can prove where the file sink went without touching the real
    // user log; it never changes the default for a normal launch (01 §6).
    static QString defaultLogDirectory();
    static QString defaultLogFile();  // defaultLogDirectory()/tide.log
};

// 01 §6 — the only supported way to log a URL. The record reads `<context> url=<redacted>`;
// the redacted form is core::redactUrlForLog()'s, which removes userinfo, credential query
// values and webhook paths.
void logUrl(const std::shared_ptr<spdlog::logger>& logger, spdlog::level::level_enum level,
            std::string_view context, const QUrl& url);

// Overload for values held as text (Feed::url, a redirect target). A string that is not an
// absolute URL is logged as `<invalid-url>`: it is not trusted to be safe to print, and a
// caller's mistake must not become an unredacted log line.
void logUrl(const std::shared_ptr<spdlog::logger>& logger, spdlog::level::level_enum level,
            std::string_view context, const QString& url);

}  // namespace tide::core
