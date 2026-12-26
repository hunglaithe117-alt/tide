#include "services/tts_controller.h"

#include <algorithm>
#include <cmath>

#include "services/settings_store.h"

namespace tide::services {

using platform::SpeechState;

namespace {
const QString kRateKey = QStringLiteral("tts.rate");
const QString kVoiceKey = QStringLiteral("tts.voice");
}  // namespace

TtsController::TtsController(platform::ISpeechBridge& bridge, SettingsStore& settings,
                             QObject* parent)
    : QObject(parent), bridge_(bridge), settings_(settings) {
    connect(&bridge_, &platform::ISpeechBridge::stateChanged, this, [this](SpeechState state) {
        if (state == SpeechState::Stopped) forgetArticle();
        emit changed();
    });
    connect(&bridge_, &platform::ISpeechBridge::progressChanged, this, [this](int offset, int) {
        if (!articleId_) return;
        position_ = std::clamp<qsizetype>(spokenFrom_ + offset, 0, text_.size());
        emit progressChanged(progress());
    });
    connect(&settings_, &SettingsStore::settingChanged, this,
            [this](const QString& key, const QVariant&) {
                if (key != kRateKey && key != kVoiceKey) return;
                restartFromPosition();
                emit changed();
            });
}

TtsController::~TtsController() {
    disconnect(&bridge_, nullptr, this, nullptr);
    bridge_.stop();
}

bool TtsController::play(qint64 articleId, const QString& title, const QString& text) {
    if (text.trimmed().isEmpty()) return false;
    articleId_ = articleId;
    title_ = title;
    text_ = text;
    spokenFrom_ = 0;
    position_ = 0;
    restartOnResume_ = false;
    bridge_.speak(text_, voice(), static_cast<float>(rate()));
    // The bridge reports no state change when one article replaces another.
    emit changed();
    emit progressChanged(progress());
    return true;
}

void TtsController::togglePause() {
    if (bridge_.state() == SpeechState::Speaking) {
        bridge_.pause();
    } else if (bridge_.state() == SpeechState::Paused) {
        if (restartOnResume_) {
            restartOnResume_ = false;
            spokenFrom_ = position_;
            bridge_.speak(text_.mid(position_), voice(), static_cast<float>(rate()));
        } else {
            bridge_.resume();
        }
    }
}

void TtsController::stop() {
    bridge_.stop();
}

double TtsController::progress() const {
    return text_.isEmpty() ? 0.0
                           : static_cast<double>(position_) / static_cast<double>(text_.size());
}

double TtsController::rate() const {
    return settings_.value(kRateKey).toDouble();
}

void TtsController::setRate(double rate) {
    if (!std::isfinite(rate)) return;
    settings_.set(kRateKey, std::clamp(rate, kMinSpeechRate, kMaxSpeechRate));
}

QString TtsController::voice() const {
    return settings_.value(kVoiceKey).toString();
}

void TtsController::setVoice(const QString& identifier) {
    settings_.set(kVoiceKey, identifier);
}

// An utterance keeps the speed and voice it started with, so the rest is spoken as a new one.
void TtsController::restartFromPosition() {
    if (!articleId_) return;
    if (bridge_.state() == SpeechState::Paused) {
        restartOnResume_ = true;  // Changing the speed must not end the pause.
        return;
    }
    spokenFrom_ = position_;
    bridge_.speak(text_.mid(position_), voice(), static_cast<float>(rate()));
}

void TtsController::forgetArticle() {
    articleId_.reset();
    title_.clear();
    text_.clear();
    spokenFrom_ = 0;
    position_ = 0;
    restartOnResume_ = false;
}

}  // namespace tide::services
