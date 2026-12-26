#import <AVFoundation/AVFoundation.h>

#include "platform/mac/callback_gate.h"
#include "platform/mac/mac_bridges_internal.h"
#include "platform/mac/speech_text.h"

#include <QPointer>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <vector>

@interface TideSpeechDelegate : NSObject <AVSpeechSynthesizerDelegate> {
@public
    std::function<void(AVSpeechUtterance*)> _started;
    std::function<void(AVSpeechUtterance*)> _finished;
    std::function<void(AVSpeechUtterance*)> _cancelled;
    std::function<void(AVSpeechUtterance*, NSRange)> _willSpeak;
}
@end

@implementation TideSpeechDelegate
- (void)speechSynthesizer:(AVSpeechSynthesizer*)synthesizer
    didStartSpeechUtterance:(AVSpeechUtterance*)utterance {
    _started(utterance);
}
- (void)speechSynthesizer:(AVSpeechSynthesizer*)synthesizer
    didFinishSpeechUtterance:(AVSpeechUtterance*)utterance {
    _finished(utterance);
}
- (void)speechSynthesizer:(AVSpeechSynthesizer*)synthesizer
    didCancelSpeechUtterance:(AVSpeechUtterance*)utterance {
    _cancelled(utterance);
}
- (void)speechSynthesizer:(AVSpeechSynthesizer*)synthesizer
    willSpeakRangeOfSpeechString:(NSRange)range
                       utterance:(AVSpeechUtterance*)utterance {
    _willSpeak(utterance, range);
}
@end

namespace tide::platform::mac {
namespace {

// Hands the synthesizer one chunk at a time, so stop() has no queue to drain. Callbacks are queued
// and may describe speech that was since stopped or replaced; every handler therefore ignores an
// utterance that is not the current one.
class MacSpeechBridge final : public ISpeechBridge {
public:
    explicit MacSpeechBridge(AVSpeechSynthesizer* synthesizer)
        : gate_(std::make_shared<CallbackGate>(this)),
          synthesizer_(synthesizer),
          delegate_([[TideSpeechDelegate alloc] init]) {
        const std::shared_ptr<CallbackGate> gate = gate_;
        delegate_->_started = [this, gate](AVSpeechUtterance* utterance) {
            gate->post([this, utterance] { onStarted(utterance); });
        };
        delegate_->_finished = [this, gate](AVSpeechUtterance* utterance) {
            gate->post([this, utterance] { onFinished(utterance); });
        };
        delegate_->_cancelled = [this, gate](AVSpeechUtterance* utterance) {
            gate->post([this, utterance] { onCancelled(utterance); });
        };
        delegate_->_willSpeak = [this, gate](AVSpeechUtterance* utterance, NSRange range) {
            gate->post([this, utterance, range] { onWillSpeak(utterance, range); });
        };
        synthesizer_.delegate = delegate_;
    }

    ~MacSpeechBridge() override {
        gate_->close();
        synthesizer_.delegate = nil;
        [synthesizer_ stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
    }

    QVector<SpeechVoice> availableVoices() const override {
        QVector<SpeechVoice> voices;
        for (AVSpeechSynthesisVoice* voice in AVSpeechSynthesisVoice.speechVoices) {
            voices.append({QString::fromNSString(voice.identifier),
                           QString::fromNSString(voice.name),
                           QString::fromNSString(voice.language)});
        }
        std::sort(voices.begin(), voices.end(), [](const SpeechVoice& a, const SpeechVoice& b) {
            const int byLanguage = a.language.compare(b.language);
            return byLanguage != 0 ? byLanguage < 0 : a.name.localeAwareCompare(b.name) < 0;
        });
        return voices;
    }

    void speak(const QString& plainText, const QString& voiceId, float rate) override {
        cancelSpeech();
        chunks_ = splitForSpeech(plainText);
        if (chunks_.empty()) {
            setState(SpeechState::Stopped);
            return;
        }

        voice_ = nil;  // The system's default voice.
        if (!voiceId.isEmpty()) {
            voice_ = [AVSpeechSynthesisVoice voiceWithIdentifier:voiceId.toNSString()];
            if (voice_ == nil) spdlog::warn("speech voice is not installed; using the default");
        }
        rate_ =
            mapSpeechRate(rate, AVSpeechUtteranceMinimumSpeechRate,
                          AVSpeechUtteranceDefaultSpeechRate, AVSpeechUtteranceMaximumSpeechRate);
        speakCurrentChunk();
        setState(SpeechState::Speaking);
    }

    void pause() override {
        if (state_ != SpeechState::Speaking) return;
        [synthesizer_ pauseSpeakingAtBoundary:AVSpeechBoundaryImmediate];
        setState(SpeechState::Paused);
    }

    void resume() override {
        if (state_ != SpeechState::Paused) return;
        if (utterance_ != nil) {
            [synthesizer_ continueSpeaking];
        } else {
            speakCurrentChunk();  // The previous chunk ended just as speech was paused.
        }
        setState(SpeechState::Speaking);
    }

    void stop() override {
        if (state_ == SpeechState::Stopped) return;
        cancelSpeech();
        setState(SpeechState::Stopped);
    }

    SpeechState state() const override { return state_; }

private:
    void cancelSpeech() {
        ++session_;
        chunks_.clear();
        chunkIndex_ = 0;
        if (utterance_ == nil) return;
        utterance_ = nil;
        [synthesizer_ stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
    }

    void speakCurrentChunk() {
        utterance_ =
            [AVSpeechUtterance speechUtteranceWithString:chunks_[chunkIndex_].text.toNSString()];
        utterance_.rate = rate_;
        utterance_.voice = voice_;
        [synthesizer_ speakUtterance:utterance_];
        // A synthesizer stopped or finished while paused stays paused.
        if (synthesizer_.isPaused) [synthesizer_ continueSpeaking];
    }

    // Emits last: a slot may destroy the bridge or start other speech.
    void setState(SpeechState state) {
        if (state_ == state) return;
        state_ = state;
        emit stateChanged(state);
    }

    void onStarted(AVSpeechUtterance* utterance) {
        // pause() has no effect on an utterance that has not started yet, so repeat it.
        if (utterance == utterance_ && state_ == SpeechState::Paused) {
            [synthesizer_ pauseSpeakingAtBoundary:AVSpeechBoundaryImmediate];
        }
    }

    void onWillSpeak(AVSpeechUtterance* utterance, NSRange range) {
        if (utterance != utterance_ || range.location == NSNotFound) return;
        emit progressChanged(chunks_[chunkIndex_].offset + static_cast<int>(range.location),
                             static_cast<int>(range.length));
    }

    void onFinished(AVSpeechUtterance* utterance) {
        if (utterance != utterance_) return;
        utterance_ = nil;
        ++chunkIndex_;
        if (chunkIndex_ < chunks_.size()) {
            if (state_ == SpeechState::Speaking) speakCurrentChunk();
            return;
        }

        cancelSpeech();
        const QPointer<MacSpeechBridge> self(this);
        const quint64 session = session_;
        setState(SpeechState::Stopped);
        if (!self.isNull() && session_ == session) emit finished();
    }

    // Only reached when the system cancelled speech; our own cancellations clear utterance_ first.
    void onCancelled(AVSpeechUtterance* utterance) {
        if (utterance != utterance_) return;
        utterance_ = nil;
        cancelSpeech();
        setState(SpeechState::Stopped);
    }

    std::shared_ptr<CallbackGate> gate_;
    AVSpeechSynthesizer* synthesizer_;
    TideSpeechDelegate* delegate_;  // The synthesizer only holds it weakly.
    AVSpeechSynthesisVoice* voice_ = nil;
    AVSpeechUtterance* utterance_ = nil;  // nil between chunks and when stopped.
    std::vector<SpeechChunk> chunks_;
    std::size_t chunkIndex_ = 0;
    quint64 session_ = 0;
    float rate_ = 0.0F;
    SpeechState state_ = SpeechState::Stopped;
};

}  // namespace

std::unique_ptr<ISpeechBridge> makeSpeechBridgeWithSynthesizer(AVSpeechSynthesizer* synthesizer) {
    return std::make_unique<MacSpeechBridge>(synthesizer);
}

std::unique_ptr<ISpeechBridge> makeSpeechBridge() {
    return makeSpeechBridgeWithSynthesizer([[AVSpeechSynthesizer alloc] init]);
}

}  // namespace tide::platform::mac
