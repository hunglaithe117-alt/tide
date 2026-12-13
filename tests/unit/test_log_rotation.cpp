// 01 §6 — the rotating file sink at 5 MB × 3 backups (T1.7 verification e), and the state
// shutdown() leaves behind so a later init() writes each record exactly once.
//
// Both cases drive the sinks init() actually installs: the file set and the number of records in
// it are the shipped diagnostic record, which a mock sink cannot show. TIDE_LOG_DIR redirects the
// file into a temporary directory, so nothing touches the user's log.
#include <catch2/catch_test_macros.hpp>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <cstddef>
#include <memory>
#include <string>

#include <spdlog/spdlog.h>

#include "core/log.h"

namespace {

constexpr qint64 kMaxFileBytes = 5 * 1024 * 1024;
constexpr int kMaxBackups = 3;
// One record is the 01 §6 pattern prefix (timestamp, level, thread id, logger name — well under
// 80 bytes) plus this payload, so a file can exceed the limit by at most one record before the
// sink rotates.
constexpr qsizetype kPayloadBytes = 1024;
constexpr qint64 kOneRecordBytes = kPayloadBytes + 256;

// TIDE_LOG_DIR decides where Logger::defaultLogFile() points (01 §6). The previous value is put
// back afterwards so this case cannot leak a path into another test.
class LogDirectoryOverride {
public:
    explicit LogDirectoryOverride(const QString& path) : previous_(qgetenv("TIDE_LOG_DIR")) {
        qputenv("TIDE_LOG_DIR", path.toUtf8());
    }

    ~LogDirectoryOverride() {
        if (previous_.isNull()) {
            qunsetenv("TIDE_LOG_DIR");
        } else {
            qputenv("TIDE_LOG_DIR", previous_);
        }
    }

    LogDirectoryOverride(const LogDirectoryOverride&) = delete;
    LogDirectoryOverride& operator=(const LogDirectoryOverride&) = delete;

private:
    QByteArray previous_;
};

bool initLogger(const tide::core::LogConfig& config) {
    QString error;
    const bool installed = tide::core::Logger::init(config, &error);
    INFO(error.toStdString());
    return installed;
}

// Current file plus its rotations, in name order: tide.log, tide.1.log, tide.2.log, tide.3.log.
QStringList logFiles(const QString& directory) {
    return QDir(directory).entryList({QStringLiteral("tide*.log")}, QDir::Files, QDir::Name);
}

QString readText(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return {};
    }
    return QString::fromUtf8(file.readAll());
}

}  // namespace

TEST_CASE("test_log_rotation_keeps_the_current_file_and_three_backups", "[log_rotation]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString logDirectory = dir.filePath(QStringLiteral("logs"));
    const LogDirectoryOverride logDir(logDirectory);

    tide::core::LogConfig config;
    config.toFile = true;
    config.toStderr = false;
    config.level = tide::core::LogLevel::Info;
    config.maxFileBytes = static_cast<std::size_t>(kMaxFileBytes);
    config.maxBackups = static_cast<std::size_t>(kMaxBackups);
    REQUIRE(initLogger(config));
    // The override is the whole point of the environment variable: the sink went to the sandbox,
    // not to ~/Library/Logs/Tide.
    const QString expectedPath = QDir(logDirectory).filePath(QStringLiteral("tide.log"));
    CHECK(tide::core::Logger::defaultLogFile() == expectedPath);

    const std::shared_ptr<spdlog::logger> logger = tide::core::Logger::get("app");
    REQUIRE(logger != nullptr);

    // More than the configured bound (current file plus every backup), so all three rotations
    // happen; the margin covers the records the pattern prefix adds on top of the payload.
    const qint64 bytesToWrite = kMaxFileBytes * (kMaxBackups + 1) + kMaxFileBytes / 2;
    const int recordCount = static_cast<int>(bytesToWrite / kPayloadBytes);
    const std::string filler(static_cast<std::size_t>(kPayloadBytes), 'x');
    for (int index = 0; index < recordCount; ++index) {
        logger->info("{}{:08}", filler, index);
    }
    const QString lastMarker = QStringLiteral("rotation last record T1.7-e");
    logger->info("{}", lastMarker.toStdString());
    tide::core::Logger::shutdown();

    const QStringList files = logFiles(logDirectory);
    INFO(files.join(QLatin1Char(' ')).toStdString());
    // 01 §6 — the current file plus at most kMaxBackups rotations: a fourth file would mean the
    // sink never pruned the oldest one.
    REQUIRE(files.contains(QStringLiteral("tide.log")));
    CHECK(files.size() == kMaxBackups + 1);
    for (int index = 1; index <= kMaxBackups; ++index) {
        CHECK(files.contains(QStringLiteral("tide.%1.log").arg(index)));
    }

    qint64 totalBytes = 0;
    for (const QString& name : files) {
        const qint64 size = QFileInfo(QDir(logDirectory).filePath(name)).size();
        totalBytes += size;
        // Rotation happens before a record would take a file past the limit, so one record is
        // the most a single file can overshoot by.
        CHECK(size <= kMaxFileBytes + kOneRecordBytes);
    }
    const qint64 bound = kMaxFileBytes * (kMaxBackups + 1);
    CHECK(totalBytes <= bound + kOneRecordBytes);

    // The newest file is the one still being written, so it ends with the last record.
    const QString current = readText(QDir(logDirectory).filePath(QStringLiteral("tide.log")));
    INFO(current.right(200).toStdString());
    CHECK(current.contains(lastMarker));
    CHECK(current.trimmed().endsWith(lastMarker));
}

TEST_CASE("test_logger_reinit_after_shutdown_writes_each_record_once", "[log_rotation]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString firstPath = dir.filePath(QStringLiteral("first/tide.log"));
    const QString secondPath = dir.filePath(QStringLiteral("second/tide.log"));
    // Whatever an earlier case left installed is dropped first: this case is about the state
    // shutdown() leaves, not about what ran before it.
    tide::core::Logger::shutdown();

    tide::core::LogConfig first;
    first.filePath = firstPath;
    REQUIRE(initLogger(first));
    tide::core::Logger::get("app")->info("first session record");
    tide::core::Logger::shutdown();

    // Nothing may reach the file that just closed: shutdown() returns spdlog's default logger to
    // a null sink, so a late spdlog::info() (a storage-thread warning arriving after shutdown)
    // is discarded instead of holding the rotating sink open across the next init().
    spdlog::info("record between sessions");

    tide::core::LogConfig second;
    second.filePath = secondPath;
    REQUIRE(initLogger(second));
    tide::core::Logger::get("app")->info("second session named record");
    spdlog::info("second session default record");
    tide::core::Logger::shutdown();

    const QString firstContents = readText(firstPath);
    INFO(firstContents.toStdString());
    CHECK(firstContents.contains(QStringLiteral("first session record")));
    CHECK_FALSE(firstContents.contains(QStringLiteral("record between sessions")));
    CHECK_FALSE(firstContents.contains(QStringLiteral("second session")));

    const QString secondContents = readText(secondPath);
    INFO(secondContents.toStdString());
    // Exactly one line per call: a sink surviving the first session, or the new sinks being
    // attached on top of the old ones, would write every record twice.
    CHECK(secondContents.count(QStringLiteral("second session named record")) == 1);
    CHECK(secondContents.count(QStringLiteral("second session default record")) == 1);
    CHECK_FALSE(secondContents.contains(QStringLiteral("first session record")));
}

TEST_CASE("test_logger_shutdown_releases_the_registry_copy_of_app", "[log_rotation]") {
    // spdlog's registry keeps the default logger it was handed under the name "app". Clearing
    // Logger's own map leaves that copy — and the rotating sink owning the open file — alive, so
    // shutdown() has to drop the registry entry too.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const LogDirectoryOverride logDir(dir.filePath(QStringLiteral("logs")));

    tide::core::LogConfig config;
    config.toFile = true;
    config.toStderr = false;
    config.level = tide::core::LogLevel::Info;
    REQUIRE(initLogger(config));
    // init() installs the "app" logger as the default, which registers it by name.
    REQUIRE(spdlog::get("app") != nullptr);

    tide::core::Logger::shutdown();

    CHECK(spdlog::get("app") == nullptr);
}
