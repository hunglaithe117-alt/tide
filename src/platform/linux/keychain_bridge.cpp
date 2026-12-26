#include "platform/linux/linux_bridges.h"

#include <QProcess>
#include <QStandardPaths>

#include <spdlog/spdlog.h>

#include <memory>

namespace tide::platform::linux_impl {
namespace {

constexpr int kStartTimeoutMs = 5000;
constexpr int kFinishTimeoutMs = 10000;
constexpr int kKillWaitMs = 1000;
constexpr const char* kService = "app.tide.reader";

bool fail(const char* operation, const QString& reason, QString* error) {
    const QString message =
        QStringLiteral("Keychain %1 failed: %2").arg(QString::fromLatin1(operation), reason);
    spdlog::warn("{}", message.toStdString());
    if (error != nullptr) *error = message;
    return false;
}

struct CommandResult {
    bool started = false;
    bool timedOut = false;
    QProcess::ExitStatus exitStatus = QProcess::CrashExit;
    int exitCode = -1;
    QByteArray stdoutData;
    QString stderrText;
};

CommandResult runSecretTool(const QString& program, const QStringList& args,
                            const QByteArray* stdinData) {
    CommandResult result;
    QProcess process;
    process.start(program, args);
    if (!process.waitForStarted(kStartTimeoutMs)) {
        result.stderrText = process.errorString();
        return result;
    }
    result.started = true;

    if (stdinData != nullptr && !stdinData->isEmpty()) {
        process.write(*stdinData);
    }
    process.closeWriteChannel();

    if (!process.waitForFinished(kFinishTimeoutMs)) {
        result.timedOut = true;
        process.kill();
        process.waitForFinished(kKillWaitMs);
        result.stderrText = QStringLiteral("secret-tool timed out");
        return result;
    }

    result.exitStatus = process.exitStatus();
    result.exitCode = process.exitCode();
    result.stdoutData = process.readAllStandardOutput();
    result.stderrText = QString::fromUtf8(process.readAllStandardError()).trimmed();
    return result;
}

QString failureReason(const CommandResult& result) {
    if (!result.stderrText.isEmpty()) return result.stderrText;
    if (!result.started) return QStringLiteral("could not start secret-tool");
    if (result.timedOut) return QStringLiteral("secret-tool timed out");
    if (result.exitStatus != QProcess::NormalExit) {
        return QStringLiteral("secret-tool terminated abnormally");
    }
    return QStringLiteral("exit code %1").arg(result.exitCode);
}

class LinuxKeychainBridge final : public IKeychainBridge {
public:
    bool setSecret(const QString& key, const QString& secret, QString* error) override {
        const QString program = prepare(key, "write", error);
        if (program.isEmpty()) return false;

        // toUtf8() would silently replace an unpaired surrogate and store a different secret.
        if (!secret.isValidUtf16()) {
            return fail("write", QStringLiteral("invalid UTF-16 secret"), error);
        }

        const QByteArray payload = secret.toUtf8();
        const QStringList args{
            QStringLiteral("store"),
            QStringLiteral("--label=Tide"),
            QStringLiteral("--"),
            QStringLiteral("service"),
            QString::fromLatin1(kService),
            QStringLiteral("account"),
            key,
        };
        const CommandResult result = runSecretTool(program, args, &payload);
        if (result.started && !result.timedOut && result.exitStatus == QProcess::NormalExit &&
            result.exitCode == 0) {
            return true;
        }
        return fail("write", failureReason(result), error);
    }

    std::optional<QString> getSecret(const QString& key, QString* error) const override {
        const QString program = prepare(key, "read", error);
        if (program.isEmpty()) return std::nullopt;

        const QStringList args{
            QStringLiteral("lookup"),
            QStringLiteral("--"),
            QStringLiteral("service"),
            QString::fromLatin1(kService),
            QStringLiteral("account"),
            key,
        };
        const CommandResult result = runSecretTool(program, args, nullptr);
        if (!result.started || result.timedOut || result.exitStatus != QProcess::NormalExit) {
            fail("read", failureReason(result), error);
            return std::nullopt;
        }
        if (result.exitCode == 0) {
            // secret-tool lookup appends a single trailing newline to the secret on stdout.
            QByteArray data = result.stdoutData;
            if (data.endsWith('\n')) data.chop(1);
            return QString::fromUtf8(data);
        }
        // libsecret exits with code 1 and empty stderr when no item matches.
        if (result.exitCode == 1 && result.stderrText.isEmpty()) return std::nullopt;
        fail("read", failureReason(result), error);
        return std::nullopt;
    }

    bool deleteSecret(const QString& key, QString* error) override {
        const QString program = prepare(key, "delete", error);
        if (program.isEmpty()) return false;

        const QStringList args{
            QStringLiteral("clear"),
            QStringLiteral("--"),
            QStringLiteral("service"),
            QString::fromLatin1(kService),
            QStringLiteral("account"),
            key,
        };
        const CommandResult result = runSecretTool(program, args, nullptr);
        if (!result.started || result.timedOut || result.exitStatus != QProcess::NormalExit) {
            return fail("delete", failureReason(result), error);
        }
        // Some libsecret versions exit 0 when nothing matched, others exit 1 with empty stderr.
        if (result.exitCode == 0 || (result.exitCode == 1 && result.stderrText.isEmpty())) {
            return true;
        }
        return fail("delete", failureReason(result), error);
    }

private:
    static QString prepare(const QString& key, const char* operation, QString* error) {
        if (error != nullptr) error->clear();
        if (key.isEmpty()) {
            fail(operation, QStringLiteral("empty key"), error);
            return {};
        }
        const QString program = QStandardPaths::findExecutable(QStringLiteral("secret-tool"));
        if (program.isEmpty()) {
            fail(operation, QStringLiteral("secret-tool is not installed"), error);
            return {};
        }
        return program;
    }
};

}  // namespace

std::unique_ptr<IKeychainBridge> makeKeychainBridge() {
    return std::make_unique<LinuxKeychainBridge>();
}

}  // namespace tide::platform::linux_impl
