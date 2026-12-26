#include "platform/linux/linux_bridges.h"

#include "platform/mac/speech_text.h"

#include <QPointer>
#include <QProcess>
#include <QStandardPaths>

#include <spdlog/spdlog.h>

#include <sys/types.h>

#include <cmath>
#include <csignal>
#include <cstddef>
#include <memory>
#include <vector>

namespace tide::platform::linux_impl {
namespace {

constexpr int kTerminateWaitMs = 250;

enum class SpeechBackend {
    None,
    SpdSay,
    Espeak,
};

struct DetectedBackend {
    SpeechBackend kind = SpeechBackend::None;
    QString program;
};

DetectedBackend detectBackend() {
    if (const QString path = QStandardPaths::findExecutable(QStringLiteral("spd-say"));
        !path.isEmpty()) {
        return {SpeechBackend::SpdSay, path};
    }
    if (const QString path = QStandardPaths::findExecutable(QStringLiteral("espeak-ng"));
        !path.isEmpty()) {
        return {SpeechBackend::Espeak, path};
    }
    if (const QString path = QStandardPaths::findExecutable(QStringLiteral("espeak"));
        !path.isEmpty()) {
        return {SpeechBackend::Espeak, path};
    }
    return {};
}

void runDetachedQuiet(const QString& program, const QStringList& args) {
    QProcess process;
    process.setProgram(program);
    process.setArguments(args);
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    process.startDetached();
}

void sendSignal(const QProcess* process, int sig) {
    if (process == nullptr) return;
    const qint64 pid = process->processId();
    if (pid <= 0) return;
    ::kill(static_cast<pid_t>(pid), sig);
}

class LinuxSpeechBridge final : public ISpeechBridge {
public:
    ~LinuxSpeechBridge() override { cancelSpeech(); }

    QVector<SpeechVoice> availableVoices() const override { return {}; }

    void speak(const QString& plainText, const QString& voiceId, float rate) override {
        cancelSpeech();
        chunks_ = mac::splitForSpeech(plainText);
        if (chunks_.empty()) {
            setState(SpeechState::Stopped);
            return;
        }

        backend_ = detectBackend();
        if (backend_.kind == SpeechBackend::None) {
            chunks_.clear();
            warnUnavailableOnce();
            setState(SpeechState::Stopped);
            return;
        }

        voiceId_ = voiceId;
        rate_ = rate;
        speakCurrentChunk();
        if (process_) setState(SpeechState::Speaking);
    }

    void pause() override {
        if (state_ != SpeechState::Speaking) return;
        if (backend_.kind == SpeechBackend::SpdSay) {
            runDetachedQuiet(backend_.program, {QStringLiteral("-P")});
        } else if (backend_.kind == SpeechBackend::Espeak) {
            sendSignal(process_.get(), SIGSTOP);
        }
        setState(SpeechState::Paused);
    }

    void resume() override {
        if (state_ != SpeechState::Paused) return;
        if (process_) {
            if (backend_.kind == SpeechBackend::SpdSay) {
                runDetachedQuiet(backend_.program, {QStringLiteral("-R")});
            } else if (backend_.kind == SpeechBackend::Espeak) {
                sendSignal(process_.get(), SIGCONT);
            }
            setState(SpeechState::Speaking);
            return;
        }
        // Previous chunk finished just as speech was paused.
        if (chunkIndex_ < chunks_.size()) {
            speakCurrentChunk();
            if (process_) setState(SpeechState::Speaking);
        } else {
            setState(SpeechState::Stopped);
        }
    }

    void stop() override {
        if (state_ == SpeechState::Stopped) return;
        cancelSpeech();
        setState(SpeechState::Stopped);
    }

    SpeechState state() const override { return state_; }

private:
    static void warnUnavailableOnce() {
        static bool warned = false;
        if (warned) return;
        warned = true;
        spdlog::warn("no speech CLI (spd-say, espeak-ng, espeak) found; TTS is unavailable");
    }

    QStringList buildChunkArgs(const QString& text) const {
        QStringList args;
        if (backend_.kind == SpeechBackend::SpdSay) {
            // -w waits for speech to finish so chunk progression and finished() stay accurate.
            args.append(QStringLiteral("-w"));
            const int mapped =
                static_cast<int>(std::lround(mac::mapSpeechRate(rate_, -100.0F, 0.0F, 100.0F)));
            args.append(QStringLiteral("-r"));
            args.append(QString::number(mapped));
            if (!voiceId_.isEmpty()) {
                args.append(QStringLiteral("-y"));
                args.append(voiceId_);
            }
        } else {
            const int wpm =
                static_cast<int>(std::lround(mac::mapSpeechRate(rate_, 80.0F, 175.0F, 450.0F)));
            args.append(QStringLiteral("-s"));
            args.append(QString::number(wpm));
            if (!voiceId_.isEmpty()) {
                args.append(QStringLiteral("-v"));
                args.append(voiceId_);
            }
        }
        args.append(QStringLiteral("--"));
        args.append(text);
        return args;
    }

    void terminateProcess() {
        if (!process_) return;
        std::unique_ptr<QProcess> process = std::move(process_);
        QObject::disconnect(process.get(), nullptr, this, nullptr);
        if (process->state() != QProcess::NotRunning) {
            if (backend_.kind == SpeechBackend::Espeak) sendSignal(process.get(), SIGCONT);
            process->terminate();
            if (!process->waitForFinished(kTerminateWaitMs)) {
                process->kill();
                process->waitForFinished(kTerminateWaitMs);
            }
        }
    }

    void cancelSpeech() {
        ++session_;
        chunks_.clear();
        chunkIndex_ = 0;
        const bool hadProcess = static_cast<bool>(process_);
        terminateProcess();
        if (hadProcess && backend_.kind == SpeechBackend::SpdSay && !backend_.program.isEmpty()) {
            runDetachedQuiet(backend_.program, {QStringLiteral("-C")});
        }
    }

    void speakCurrentChunk() {
        terminateProcess();
        const mac::SpeechChunk& chunk = chunks_[chunkIndex_];
        const quint64 session = session_;

        auto process = std::make_unique<QProcess>(this);
        process->setStandardInputFile(QProcess::nullDevice());
        process->setStandardOutputFile(QProcess::nullDevice());
        process->setStandardErrorFile(QProcess::nullDevice());

        QObject::connect(
            process.get(), &QProcess::finished, this,
            [this, session](int exitCode, QProcess::ExitStatus exitStatus) {
                onChunkFinished(session, exitCode, exitStatus);
            },
            Qt::QueuedConnection);
        QObject::connect(
            process.get(), &QProcess::errorOccurred, this,
            [this, session](QProcess::ProcessError error) {
                if (error == QProcess::FailedToStart) onChunkFailed(session);
            },
            Qt::QueuedConnection);

        process->start(backend_.program, buildChunkArgs(chunk.text));
        if (process->state() == QProcess::NotRunning &&
            process->error() == QProcess::FailedToStart) {
            onChunkFailed(session);
            return;
        }
        process_ = std::move(process);
        emit progressChanged(chunk.offset, static_cast<int>(chunk.text.size()));
    }

    void onChunkFinished(quint64 session, int exitCode, QProcess::ExitStatus exitStatus) {
        if (session != session_) return;
        process_.reset();
        if (exitStatus != QProcess::NormalExit || exitCode != 0) {
            cancelSpeech();
            setState(SpeechState::Stopped);
            return;
        }

        ++chunkIndex_;
        if (chunkIndex_ < chunks_.size()) {
            if (state_ == SpeechState::Speaking) speakCurrentChunk();
            return;
        }

        cancelSpeech();
        const QPointer<LinuxSpeechBridge> self(this);
        const quint64 endedSession = session_;
        setState(SpeechState::Stopped);
        if (!self.isNull() && session_ == endedSession) emit finished();
    }

    void onChunkFailed(quint64 session) {
        if (session != session_) return;
        cancelSpeech();
        setState(SpeechState::Stopped);
    }

    // Emits last: a slot may destroy the bridge or start other speech.
    void setState(SpeechState state) {
        if (state_ == state) return;
        state_ = state;
        emit stateChanged(state);
    }

    DetectedBackend backend_;
    std::unique_ptr<QProcess> process_;
    std::vector<mac::SpeechChunk> chunks_;
    std::size_t chunkIndex_ = 0;
    quint64 session_ = 0;
    QString voiceId_;
    float rate_ = 1.0F;
    SpeechState state_ = SpeechState::Stopped;
};

}  // namespace

std::unique_ptr<ISpeechBridge> makeSpeechBridge() {
    return std::make_unique<LinuxSpeechBridge>();
}

}  // namespace tide::platform::linux_impl
