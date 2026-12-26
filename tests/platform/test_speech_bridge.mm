// Silent: a fake synthesizer records calls, and the one real render goes to a buffer, never to the
// speakers.
#import <AVFoundation/AVFoundation.h>

#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>

#include <thread>

#include "mac_test_support.h"
#include "platform/mac/mac_bridges_internal.h"

using tide::platform::ISpeechBridge;
using tide::platform::SpeechState;
using tide::platform::mac::makeSpeechBridge;
using tide::platform::mac::makeSpeechBridgeWithSynthesizer;

@interface FakeSynthesizer : AVSpeechSynthesizer
@property(nonatomic) NSMutableArray<AVSpeechUtterance*>* spoken;
@property(nonatomic) int pauses;
@property(nonatomic) int continues;
@property(nonatomic) int stops;
@property(nonatomic) BOOL fakePaused;
@end

@implementation FakeSynthesizer
- (instancetype)init {
    if ((self = [super init])) _spoken = [NSMutableArray array];
    return self;
}
- (void)speakUtterance:(AVSpeechUtterance*)utterance {
    [self.spoken addObject:utterance];
}
- (BOOL)pauseSpeakingAtBoundary:(AVSpeechBoundary)boundary {
    self.pauses++;
    return YES;
}
- (BOOL)continueSpeaking {
    self.continues++;
    self.fakePaused = NO;
    return YES;
}
- (BOOL)stopSpeakingAtBoundary:(AVSpeechBoundary)boundary {
    self.stops++;
    return YES;
}
- (BOOL)isPaused {
    return self.fakePaused;
}
- (void)finish:(NSUInteger)index {
    [self.delegate speechSynthesizer:self didFinishSpeechUtterance:self.spoken[index]];
}
@end

// The real engine and its real callbacks, rendering into a buffer that is thrown away.
@interface BufferSynthesizer : AVSpeechSynthesizer
@property(nonatomic) BOOL writing;
@end

@implementation BufferSynthesizer
- (void)speakUtterance:(AVSpeechUtterance*)utterance {
    // writeUtterance itself calls speakUtterance, after redirecting the audio to the callback.
    if (self.writing) {
        [super speakUtterance:utterance];
        return;
    }
    self.writing = YES;
    [super writeUtterance:utterance
         toBufferCallback:^(AVAudioBuffer* buffer){
         }];
    self.writing = NO;
}
@end

namespace {

// Two paragraphs that need one chunk each.
QString twoParagraphs() {
    return QString(1500, QLatin1Char('a')) + QStringLiteral("\n\n") +
           QString(1500, QLatin1Char('b'));
}

void settle() {
    QCoreApplication::processEvents();
}

}  // namespace

TEST_CASE("speech plays chunk by chunk with offsets into the whole text", "[speech_bridge]") {
    FakeSynthesizer* synth = [[FakeSynthesizer alloc] init];
    const auto bridge = makeSpeechBridgeWithSynthesizer(synth);
    QSignalSpy progress(bridge.get(), &ISpeechBridge::progressChanged);
    QSignalSpy finished(bridge.get(), &ISpeechBridge::finished);
    QSignalSpy states(bridge.get(), &ISpeechBridge::stateChanged);

    bridge->speak(twoParagraphs(), {}, 1.0F);
    REQUIRE(bridge->state() == SpeechState::Speaking);
    REQUIRE(synth.spoken.count == 1);
    REQUIRE(synth.spoken[0].rate == AVSpeechUtteranceDefaultSpeechRate);

    [synth.delegate speechSynthesizer:synth
         willSpeakRangeOfSpeechString:NSMakeRange(10, 5)
                            utterance:synth.spoken[0]];
    [synth finish:0];
    settle();
    REQUIRE(synth.spoken.count == 2);
    [synth.delegate speechSynthesizer:synth
         willSpeakRangeOfSpeechString:NSMakeRange(10, 5)
                            utterance:synth.spoken[1]];
    settle();
    REQUIRE(progress.count() == 2);
    REQUIRE(progress[0][0].toInt() == 10);
    REQUIRE(progress[1][0].toInt() == 1502 + 10);
    REQUIRE(progress[1][1].toInt() == 5);
    REQUIRE(finished.isEmpty());

    [synth finish:1];
    settle();
    REQUIRE(finished.count() == 1);
    REQUIRE(states.count() == 2);
    REQUIRE(bridge->state() == SpeechState::Stopped);
}

TEST_CASE("pause and resume survive every race with a chunk", "[speech_bridge]") {
    FakeSynthesizer* synth = [[FakeSynthesizer alloc] init];
    const auto bridge = makeSpeechBridgeWithSynthesizer(synth);
    bridge->pause();
    bridge->resume();
    REQUIRE(bridge->state() == SpeechState::Stopped);
    REQUIRE(synth.pauses == 0);

    bridge->speak(twoParagraphs(), {}, 1.0F);
    bridge->pause();
    REQUIRE(bridge->state() == SpeechState::Paused);

    // The utterance only starts now, so the pause has to be repeated.
    [synth.delegate speechSynthesizer:synth didStartSpeechUtterance:synth.spoken[0]];
    settle();
    REQUIRE(synth.pauses == 2);

    bridge->resume();
    REQUIRE(synth.continues == 1);

    // A chunk ends just as the user pauses: the next one waits for resume().
    [synth finish:0];
    bridge->pause();
    synth.fakePaused = YES;
    settle();
    REQUIRE(synth.spoken.count == 1);
    bridge->resume();
    REQUIRE(synth.spoken.count == 2);
    REQUIRE_FALSE(synth.isPaused);
    REQUIRE(bridge->state() == SpeechState::Speaking);
}

TEST_CASE("stopped or replaced speech no longer reports anything", "[speech_bridge]") {
    FakeSynthesizer* synth = [[FakeSynthesizer alloc] init];
    const auto bridge = makeSpeechBridgeWithSynthesizer(synth);
    QSignalSpy progress(bridge.get(), &ISpeechBridge::progressChanged);
    QSignalSpy finished(bridge.get(), &ISpeechBridge::finished);

    bridge->speak(QStringLiteral("old"), {}, 1.0F);
    [synth.delegate speechSynthesizer:synth
         willSpeakRangeOfSpeechString:NSMakeRange(0, 3)
                            utterance:synth.spoken[0]];
    [synth finish:0];  // Still queued when the new speech starts.
    bridge->speak(QStringLiteral("new"), {}, 1.0F);
    [synth.delegate speechSynthesizer:synth didCancelSpeechUtterance:synth.spoken[0]];
    settle();
    REQUIRE(progress.isEmpty());
    REQUIRE(finished.isEmpty());
    REQUIRE(bridge->state() == SpeechState::Speaking);

    bridge->stop();
    REQUIRE(synth.stops == 2);
    [synth finish:1];
    settle();
    REQUIRE(finished.isEmpty());
    REQUIRE(bridge->state() == SpeechState::Stopped);

    bridge->speak(QStringLiteral("again"), {}, 1.0F);
    bridge->speak(QStringLiteral("  \n "), {}, 1.0F);
    REQUIRE(bridge->state() == SpeechState::Stopped);
}

TEST_CASE("speech cancelled by the system stops the bridge", "[speech_bridge]") {
    FakeSynthesizer* synth = [[FakeSynthesizer alloc] init];
    const auto bridge = makeSpeechBridgeWithSynthesizer(synth);
    QSignalSpy finished(bridge.get(), &ISpeechBridge::finished);
    bridge->speak(QStringLiteral("text"), {}, 1.0F);
    [synth.delegate speechSynthesizer:synth didCancelSpeechUtterance:synth.spoken[0]];
    settle();
    REQUIRE(bridge->state() == SpeechState::Stopped);
    REQUIRE(finished.isEmpty());
}

TEST_CASE("speech callbacks arrive on the main thread, and never after death", "[speech_bridge]") {
    FakeSynthesizer* synth = [[FakeSynthesizer alloc] init];
    auto bridge = makeSpeechBridgeWithSynthesizer(synth);
    int calls = 0;
    QObject::connect(bridge.get(), &ISpeechBridge::finished, [&] {
        ++calls;
        REQUIRE(NSThread.isMainThread);
        bridge.reset();  // A slot may destroy the sender.
    });

    bridge->speak(QStringLiteral("text"), {}, 1.0F);
    id<AVSpeechSynthesizerDelegate> delegate = synth.delegate;
    AVSpeechUtterance* utterance = synth.spoken[0];
    std::thread([&] {
        [delegate speechSynthesizer:synth didFinishSpeechUtterance:utterance];
    }).join();
    REQUIRE(calls == 0);
    settle();
    REQUIRE(calls == 1);
    REQUIRE(bridge == nullptr);
    REQUIRE(synth.delegate == nil);

    // One callback pending at destruction, one arriving later from another thread.
    auto second = makeSpeechBridgeWithSynthesizer(synth);
    QObject::connect(second.get(), &ISpeechBridge::finished, [&] { ++calls; });
    second->speak(QStringLiteral("text"), {}, 1.0F);
    delegate = synth.delegate;
    utterance = synth.spoken[1];
    [delegate speechSynthesizer:synth didFinishSpeechUtterance:utterance];
    second.reset();
    std::thread([&] {
        [delegate speechSynthesizer:synth didFinishSpeechUtterance:utterance];
    }).join();
    settle();
    REQUIRE(calls == 1);
}

TEST_CASE("installed voices are listed", "[speech_bridge]") {
    const auto voices = makeSpeechBridge()->availableVoices();
    if (voices.isEmpty()) SKIP("no speech voices are installed");
    for (const auto& voice : voices) {
        REQUIRE_FALSE(voice.identifier.isEmpty());
        REQUIRE_FALSE(voice.language.isEmpty());
    }
}

TEST_CASE("the real speech engine reports progress and completion silently", "[speech_bridge]") {
    if (AVSpeechSynthesisVoice.speechVoices.count == 0) SKIP("no speech voices are installed");

    const auto bridge = makeSpeechBridgeWithSynthesizer([[BufferSynthesizer alloc] init]);
    QSignalSpy progress(bridge.get(), &ISpeechBridge::progressChanged);
    QSignalSpy finished(bridge.get(), &ISpeechBridge::finished);
    const QString sentence = QStringLiteral("The quick brown fox jumps. ");
    const QString text = sentence.repeated(70) + QStringLiteral("\n\nLast words here.");
    bridge->speak(text, {}, 2.5F);

    // Some machines have voices but no working speech service, such as a CI runner.
    if (!pumpUntil([&] { return !progress.isEmpty(); }, 15.0)) SKIP("speech service is silent");
    REQUIRE(pumpUntil([&] { return !finished.isEmpty(); }, 60.0));

    int previous = -1;
    for (const auto& range : progress) {
        const int offset = range[0].toInt();
        REQUIRE(offset >= previous);
        REQUIRE(offset + range[1].toInt() <= text.size());
        previous = offset;
    }
    REQUIRE(previous >= text.indexOf(QStringLiteral("Last")));
}
