#include <catch2/catch_test_macros.hpp>

#include <QSignalSpy>
#include <QStringList>

#include <cmath>
#include <limits>

#include "services/tts_controller.h"
#include "support/storage_fixture.h"

using tide::platform::SpeechState;
using tide::services::TtsController;

namespace {

// Behaves like the macOS bridge: replacing speech reports no state change.
class FakeSpeechBridge final : public tide::platform::ISpeechBridge {
public:
    QVector<tide::platform::SpeechVoice> availableVoices() const override {
        return {{QStringLiteral("v1"), QStringLiteral("Linh"), QStringLiteral("vi-VN")}};
    }
    void speak(const QString& text, const QString& voice, float speed) override {
        spoken.append(text);
        lastVoice = voice;
        lastRate = speed;
        set(SpeechState::Speaking);
    }
    void pause() override {
        if (state_ == SpeechState::Speaking) set(SpeechState::Paused);
    }
    void resume() override {
        ++resumes;
        if (state_ == SpeechState::Paused) set(SpeechState::Speaking);
    }
    void stop() override { set(SpeechState::Stopped); }
    SpeechState state() const override { return state_; }

    void reach(int offset) { emit progressChanged(offset, 3); }
    void end() {
        set(SpeechState::Stopped);
        emit finished();
    }

    QStringList spoken;
    QString lastVoice;
    float lastRate = 0.0F;
    int resumes = 0;

private:
    void set(SpeechState state) {
        if (state == state_) return;
        state_ = state;
        emit stateChanged(state);
    }
    SpeechState state_ = SpeechState::Stopped;
};

struct Player {
    tide::test::StorageFixture storage;
    FakeSpeechBridge bridge;
    TtsController tts{bridge, storage.settings()};
};

const QString kText = QStringLiteral("one two three four");

}  // namespace

TEST_CASE("tts plays, pauses and stops one article", "[tts_controller]") {
    Player player;
    REQUIRE(player.tts.play(7, QStringLiteral("Title"), kText));
    REQUIRE(player.tts.articleId() == 7);
    REQUIRE(player.tts.state() == SpeechState::Speaking);

    player.tts.togglePause();
    REQUIRE(player.tts.state() == SpeechState::Paused);
    REQUIRE(player.tts.articleId() == 7);
    player.tts.togglePause();
    REQUIRE(player.tts.state() == SpeechState::Speaking);
    REQUIRE(player.bridge.resumes == 1);

    player.tts.stop();
    REQUIRE(player.tts.state() == SpeechState::Stopped);
    REQUIRE_FALSE(player.tts.articleId().has_value());
    player.tts.togglePause();
    REQUIRE(player.bridge.spoken.size() == 1);
}

TEST_CASE("tts refuses blank text and keeps playing", "[tts_controller]") {
    Player player;
    REQUIRE_FALSE(player.tts.play(1, QString(), QStringLiteral(" \n\t ")));
    REQUIRE(player.bridge.spoken.isEmpty());
    REQUIRE(player.tts.play(2, QString(), kText));
    REQUIRE_FALSE(player.tts.play(3, QString(), QString()));
    REQUIRE(player.tts.articleId() == 2);
}

TEST_CASE("tts announces a replaced article", "[tts_controller]") {
    Player player;
    player.tts.play(1, QStringLiteral("A"), kText);
    player.bridge.reach(8);
    QSignalSpy changed(&player.tts, &TtsController::changed);
    player.tts.play(2, QStringLiteral("B"), kText);
    REQUIRE(changed.count() == 1);
    REQUIRE(player.tts.articleId() == 2);
    REQUIRE(player.tts.progress() == 0.0);
}

TEST_CASE("tts changes speed and voice from the current word", "[tts_controller]") {
    Player player;
    player.tts.play(1, QString(), kText);
    player.bridge.reach(4);
    player.tts.setRate(1.5);
    REQUIRE(player.bridge.spoken.last() == QStringLiteral("two three four"));
    REQUIRE(player.bridge.lastRate == 1.5F);

    // Offsets now count from the restarted text.
    player.bridge.reach(4);
    REQUIRE(player.tts.progress() == 8.0 / 18.0);
    player.tts.setVoice(QStringLiteral("v1"));
    REQUIRE(player.bridge.spoken.last() == QStringLiteral("three four"));
    REQUIRE(player.bridge.lastVoice == QStringLiteral("v1"));
}

TEST_CASE("tts stays paused when the speed changes", "[tts_controller]") {
    Player player;
    player.tts.play(1, QString(), kText);
    player.bridge.reach(4);
    player.tts.togglePause();
    player.tts.setRate(2.0);
    REQUIRE(player.tts.state() == SpeechState::Paused);
    REQUIRE(player.bridge.spoken.size() == 1);
    player.tts.togglePause();
    REQUIRE(player.tts.state() == SpeechState::Speaking);
    REQUIRE(player.bridge.spoken.last() == QStringLiteral("two three four"));
    REQUIRE(player.bridge.lastRate == 2.0F);
}

TEST_CASE("tts clamps the speed", "[tts_controller]") {
    Player player;
    player.tts.setRate(99.0);
    REQUIRE(player.tts.rate() == tide::services::kMaxSpeechRate);
    player.tts.setRate(-1.0);
    REQUIRE(player.tts.rate() == tide::services::kMinSpeechRate);
    player.tts.setRate(std::numeric_limits<double>::quiet_NaN());
    REQUIRE(player.tts.rate() == tide::services::kMinSpeechRate);
}

TEST_CASE("tts forgets the article when speech ends by itself", "[tts_controller]") {
    Player player;
    player.tts.play(1, QStringLiteral("A"), kText);
    player.bridge.end();
    REQUIRE_FALSE(player.tts.articleId().has_value());
    REQUIRE(player.tts.progress() == 0.0);
    player.bridge.reach(5);  // A late callback.
    REQUIRE(player.tts.progress() == 0.0);
}

TEST_CASE("tts stops the engine when it is destroyed", "[tts_controller]") {
    tide::test::StorageFixture storage;
    FakeSpeechBridge bridge;
    {
        TtsController tts(bridge, storage.settings());
        tts.play(1, QString(), kText);
    }
    REQUIRE(bridge.state() == SpeechState::Stopped);
}
