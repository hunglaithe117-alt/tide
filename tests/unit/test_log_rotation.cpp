// The rotating file sink (5 MB x 3 backups), and the state shutdown() leaves behind so a later
// init() writes each record exactly once.
//
// Both cases use the sinks init() actually installs, which a mock sink cannot show.
// TIDE_LOG_DIR redirects the file into a temporary directory, so the user's log is untouched.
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
// One record is the log pattern prefix (well under 80 bytes) plus this payload, so a file can
// exceed the limit by at most one record before the sink rotates.
constexpr qsizetype kPayloadBytes = 1024;
constexpr qint64 kOneRecordBytes = kPayloadBytes + 256;

// Restores the previous TIDE_LOG_DIR so it cannot leak into another test.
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
    const QString expectedPath = QDir(logDirectory).filePath(QStringLiteral("tide.log"));
    CHECK(tide::core::Logger::defaultLogFile() == expectedPath);

    const std::shared_ptr<spdlog::logger> logger = tide::core::Logger::get("app");
    REQUIRE(logger != nullptr);

    // Enough to force all three rotations, with margin.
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
    // A fourth rotated file would mean the sink never pruned the oldest one.
    REQUIRE(files.contains(QStringLiteral("tide.log")));
    CHECK(files.size() == kMaxBackups + 1);
    for (int index = 1; index <= kMaxBackups; ++index) {
        CHECK(files.contains(QStringLiteral("tide.%1.log").arg(index)));
    }

    qint64 totalBytes = 0;
    for (const QString& name : files) {
        const qint64 size = QFileInfo(QDir(logDirectory).filePath(name)).size();
        totalBytes += size;
        // The sink rotates before a record would pass the limit, so one record is the most a file can
        // overshoot by.
        CHECK(size <= kMaxFileBytes + kOneRecordBytes);
    }
    const qint64 bound = kMaxFileBytes * (kMaxBackups + 1);
    CHECK(totalBytes <= bound + kOneRecordBytes);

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
    // Drop whatever an earlier case left installed.
    tide::core::Logger::shutdown();

    tide::core::LogConfig first;
    first.filePath = firstPath;
    REQUIRE(initLogger(first));
    tide::core::Logger::get("app")->info("first session record");
    tide::core::Logger::shutdown();

    // shutdown() points spdlog's default logger at a null sink, so a late spdlog::info() (such as a
    // storage-thread warning) cannot keep the closed file's sink alive into the next init().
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
    // A leftover or doubly attached sink would write every record twice.
    CHECK(secondContents.count(QStringLiteral("second session named record")) == 1);
    CHECK(secondContents.count(QStringLiteral("second session default record")) == 1);
    CHECK_FALSE(secondContents.contains(QStringLiteral("first session record")));
}

TEST_CASE("test_logger_shutdown_releases_the_registry_copy_of_app", "[log_rotation]") {
    // spdlog's registry holds the default logger under the name "app". Clearing only Logger's own
    // map would keep that copy, and its open file, alive.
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
