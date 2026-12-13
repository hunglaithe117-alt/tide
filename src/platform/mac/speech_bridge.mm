// 06 §6 — stub. T6.6b wraps AVSpeechSynthesizer and its paragraph queue.
#include "platform/mac/mac_bridges.h"

#include <memory>

namespace tide::platform::mac {
namespace {

class UnavailableSpeechBridge final : public ISpeechBridge {
public:
    QVector<SpeechVoice> availableVoices() const override { return {}; }
    void speak(const QString&, const QString&, float) override {}
    void pause() override {}
    void resume() override {}
    void stop() override {}
    SpeechState state() const override { return SpeechState::Stopped; }
};

}  // namespace

std::unique_ptr<ISpeechBridge> makeSpeechBridge() {
    return std::make_unique<UnavailableSpeechBridge>();
}

}  // namespace tide::platform::mac
