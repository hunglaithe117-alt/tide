// 01 §6 — a URL that reaches a log record has been through core::logUrl(), and that helper
// removes userinfo, credential query values and webhook paths. Secrets here are distinctive
// substrings, so a leak is a failing assertion rather than a review judgement.
//
// The last case is a lint aid, not a proof: it flags obvious "logger->…(url)" call sites and
// lists them, so the reviewer sees the candidate rather than trusting a grep.
//
// The sink-location cases run the shipped executable in a throwaway HOME and TIDE_LOG_DIR:
// `--smoke` must not write the user's log (01 §4.2), and a normal start must honour the
// override with the mandated pattern (01 §6) even after a second init().
#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTextStream>
#include <QUrl>

#include <memory>
#include <sstream>
#include <string>

#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/spdlog.h>

#include "core/log.h"

namespace {

std::shared_ptr<spdlog::logger> capturingLogger(std::ostringstream* stream) {
    auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(*stream, true);
    auto logger = std::make_shared<spdlog::logger>("capture", sink);
    logger->set_pattern("%v");
    logger->set_level(spdlog::level::trace);
    return logger;
}

QString captureUrl(const QUrl& url, const char* context = "fetch") {
    std::ostringstream stream;
    tide::core::logUrl(capturingLogger(&stream), spdlog::level::info, context, url);
    // The pattern formatter appends its end-of-line; the record itself is the rest.
    return QString::fromStdString(stream.str()).trimmed();
}

QString captureUrl(const QString& url) {
    std::ostringstream stream;
    tide::core::logUrl(capturingLogger(&stream), spdlog::level::info, "fetch", url);
    return QString::fromStdString(stream.str()).trimmed();
}

// A log call this lint cannot verify by reading one line: a logger call that mentions a URL.
bool looksLikeLoggingAUrl(const QString& line) {
    static const QRegularExpression logCall(
        QStringLiteral(R"((\b\w*(logger|log|LOG)\s*->)|(\bSPDLOG_[A-Z]+\s*\())"));
    static const QRegularExpression urlToken(QStringLiteral(R"(\b\w*(url|uri)\w*\b)"),
                                             QRegularExpression::CaseInsensitiveOption);
    return logCall.match(line).hasMatch() && urlToken.match(line).hasMatch();
}

// One launch of the built executable with the environment its contract talks about: HOME and
// TIDE_LOG_DIR point into a sandbox, and the Qt plugin paths of this test process are dropped
// (a build-tree app resolves Qt through its bundle rpath).
struct RunResult {
    int exitCode = -1;  // -1 for a crash or a timeout.
    QByteArray stderrText;
};

RunResult runApp(const QString& app, const QStringList& arguments, const QString& home,
                 const QString& dataDir, const QString& logDir) {
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("HOME"), home);
    environment.insert(QStringLiteral("TIDE_DATA_DIR"), dataDir);
    environment.insert(QStringLiteral("TIDE_LOG_DIR"), logDir);
    environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    for (const QString& variable : {QStringLiteral("QT_PLUGIN_PATH"),
                                    QStringLiteral("DYLD_LIBRARY_PATH"),
                                    QStringLiteral("DYLD_FRAMEWORK_PATH")}) {
        environment.remove(variable);
    }

    QProcess process;
    process.setProcessEnvironment(environment);
    process.setProgram(app);
    process.setArguments(arguments);
    process.start();

    RunResult result;
    if (!process.waitForFinished(60000)) {
        process.kill();
        process.waitForFinished(5000);
        return result;
    }
    if (process.exitStatus() == QProcess::NormalExit) result.exitCode = process.exitCode();
    result.stderrText = process.readAllStandardError();
    return result;
}

}  // namespace

TEST_CASE("test_logger_init_reapplies_the_mandated_pattern", "[log_redaction]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("tide.log"));

    tide::core::LogConfig config;
    config.filePath = path;
    config.toFile = true;
    config.toStderr = false;
    config.level = tide::core::LogLevel::Info;

    QString error;
    REQUIRE(tide::core::Logger::init(config, &error));
    // The second call replaces the sinks of the nine subsystem loggers that already exist; the
    // pattern has to be reinstalled with them (01 §6).
    REQUIRE(tide::core::Logger::init(config, &error));

    tide::core::Logger::get("app")->info("pattern check app");
    // A non-default subsystem is the case that regressed: init() reassigns the sinks of the
    // loggers it already created, and spdlog stores the pattern in the sink, so the replacement
    // sinks would print the default format unless the pattern is reinstalled with them.
    tide::core::Logger::get("db")->info("pattern check db");
    tide::core::Logger::shutdown();

    QFile file(path);
    REQUIRE(file.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString contents = QString::fromUtf8(file.readAll());
    INFO(contents.toStdString());

    const auto line = [](const QString& subsystem, const QString& message) {
        return QRegularExpression(
            QStringLiteral(R"(^\[\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}\.\d{3}\] \[info\] )"
                           R"(\[t:\d+\] \[%1\] %2$)")
                .arg(subsystem, message),
            QRegularExpression::MultilineOption);
    };
    CHECK(line(QStringLiteral("app"), QStringLiteral("pattern check app"))
              .match(contents)
              .hasMatch());
    CHECK(line(QStringLiteral("db"), QStringLiteral("pattern check db"))
              .match(contents)
              .hasMatch());
}

TEST_CASE("test_smoke_run_never_writes_the_user_log", "[log_redaction]") {
    const QString app = QStringLiteral(TIDE_APP_PATH);
    REQUIRE(QFileInfo::exists(app));

    QTemporaryDir sandbox;
    REQUIRE(sandbox.isValid());
    const QString home = sandbox.filePath(QStringLiteral("home"));
    const QString logDir = sandbox.filePath(QStringLiteral("logs"));
    const QString logPath = QDir(logDir).filePath(QStringLiteral("tide.log"));

    // 01 §4.2 — --smoke touches nothing outside TIDE_DATA_DIR. Both candidate directories are
    // inside the sandbox, so a file sink would show up here and never in a real user's home.
    const RunResult smoke =
        runApp(app, {QStringLiteral("--smoke")}, home,
               sandbox.filePath(QStringLiteral("smoke-data")), logDir);
    INFO(smoke.stderrText.toStdString());
    REQUIRE(smoke.exitCode == 0);
    CHECK_FALSE(QFile::exists(logPath));
    CHECK_FALSE(QFile::exists(QDir(home).filePath(QStringLiteral("Library/Logs/Tide/tide.log"))));

    // A normal start keeps the file sink, and TIDE_LOG_DIR is where it goes.
    const RunResult normal =
        runApp(app, {}, home, sandbox.filePath(QStringLiteral("data")), logDir);
    REQUIRE(normal.exitCode == 1);  // no primary mode in this build
    REQUIRE(QFile::exists(logPath));
    QFile log(logPath);
    REQUIRE(log.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString contents = QString::fromUtf8(log.readAll());
    INFO(contents.toStdString());
    CHECK(contents.contains(QStringLiteral("starting")));
    CHECK_FALSE(QFile::exists(QDir(home).filePath(QStringLiteral("Library/Logs/Tide/tide.log"))));
}

TEST_CASE("test_log_url_helper_removes_every_credential_from_the_record", "[log_redaction]") {
    const QString line = captureUrl(QUrl(QStringLiteral(
        "https://user:hunter2@example.com/feed?token=t0ken&key=k3y&sig=s1g&auth=4uth&page=2")));

    // The redacted form is the one core::redactUrlForLog() produces (test_redact.cpp pins it).
    REQUIRE(line == QStringLiteral(
                        "fetch url=https://example.com/feed"
                        "?token=***&key=***&sig=***&auth=***&page=2"));
    for (const QString& secret : {QStringLiteral("hunter2"), QStringLiteral("user:"),
                                  QStringLiteral("t0ken"), QStringLiteral("k3y"),
                                  QStringLiteral("s1g"), QStringLiteral("4uth")}) {
        CHECK_FALSE(line.contains(secret));
    }
}

TEST_CASE("test_log_url_helper_reduces_a_webhook_to_scheme_host_and_stars", "[log_redaction]") {
    const QString line = captureUrl(
        QUrl(QStringLiteral("https://hooks.slack.com/services/T00/B00/S3CRETW3BH00K")));

    REQUIRE(line == QStringLiteral("fetch url=https://hooks.slack.com/***"));
    CHECK_FALSE(line.contains(QStringLiteral("S3CRETW3BH00K")));
    CHECK_FALSE(line.contains(QStringLiteral("T00/B00")));
}

TEST_CASE("test_log_url_helper_accepts_the_text_form_and_redacts_it", "[log_redaction]") {
    const QString line =
        captureUrl(QStringLiteral("https://hooks.slack.com/services/S3CRET"));

    REQUIRE(line == QStringLiteral("fetch url=https://hooks.slack.com/***"));
    CHECK_FALSE(line.contains(QStringLiteral("S3CRET")));
}

TEST_CASE("test_log_url_helper_never_prints_a_string_that_is_not_a_url", "[log_redaction]") {
    // A caller that forgets to construct a QUrl must not turn an arbitrary string into a log
    // record: tokens in a hand-built relative "URL" would survive redaction otherwise.
    const QString line = captureUrl(QStringLiteral("token=abc123 not a url"));

    REQUIRE(line == QStringLiteral("fetch url=<invalid-url>"));
    CHECK_FALSE(line.contains(QStringLiteral("abc123")));
}

TEST_CASE("test_first_party_sources_log_urls_only_through_the_helper", "[log_redaction]") {
    const QDir root(QStringLiteral(TIDE_SOURCE_DIR));
    REQUIRE(root.exists());

    QStringList offenders;
    QDirIterator it(root.path(), {QStringLiteral("*.h"), QStringLiteral("*.cpp"),
                                  QStringLiteral("*.mm")},
                    QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) continue;

        QTextStream in(&file);
        int lineNumber = 0;
        while (!in.atEnd()) {
            const QString line = in.readLine();
            ++lineNumber;
            const QString trimmed = line.trimmed();
            if (trimmed.startsWith(QLatin1String("//"))) continue;
            // The helper's own implementation and its call sites are what the lint allows.
            if (line.contains(QLatin1String("logUrl("))
                || line.contains(QLatin1String("redactUrlForLog("))) {
                continue;
            }
            if (!looksLikeLoggingAUrl(line)) continue;
            offenders << QStringLiteral("%1:%2: %3")
                             .arg(root.relativeFilePath(path))
                             .arg(lineNumber)
                             .arg(trimmed);
        }
    }

    INFO("logs a URL outside core::logUrl():\n" << offenders.join(QLatin1Char('\n')).toStdString());
    REQUIRE(offenders.isEmpty());
}
