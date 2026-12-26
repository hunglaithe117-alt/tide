// Reads one article aloud at a time. It adds the current article, speed and voice settings, and a
// position to the platform speech engine. Any view may start playback; all of them see its state.
#pragma once

#include <QObject>
#include <QString>
#include <QVector>

#include <optional>

#include "platform/interfaces/speech_bridge.h"

namespace tide::services {

class SettingsStore;

inline constexpr double kMinSpeechRate = 0.75;
inline constexpr double kMaxSpeechRate = 2.5;

class TtsController : public QObject {
    Q_OBJECT

public:
    // Both references must outlive the controller.
    TtsController(platform::ISpeechBridge& bridge, SettingsStore& settings,
                  QObject* parent = nullptr);
    ~TtsController() override;

    // Replaces whatever is playing. Returns false, and changes nothing, when `text` is blank.
    bool play(qint64 articleId, const QString& title, const QString& text);
    void togglePause();
    void stop();

    platform::SpeechState state() const { return bridge_.state(); }
    // The article being spoken or paused; nullopt when stopped.
    std::optional<qint64> articleId() const { return articleId_; }
    QString title() const { return title_; }
    double progress() const;  // 0 to 1.

    // Changing either one while an article plays carries on from the current word.
    double rate() const;
    void setRate(double rate);  // Clamped to the supported range.
    QString voice() const;      // Empty for the system voice.
    void setVoice(const QString& identifier);
    QVector<platform::SpeechVoice> voices() const { return bridge_.availableVoices(); }

signals:
    void changed();  // State, article, rate or voice.
    void progressChanged(double progress);

private:
    void restartFromPosition();
    void forgetArticle();

    platform::ISpeechBridge& bridge_;
    SettingsStore& settings_;
    std::optional<qint64> articleId_;
    QString title_;
    QString text_;
    qsizetype spokenFrom_ = 0;  // Where the text last given to the bridge starts in text_.
    qsizetype position_ = 0;    // The word being spoken.
    bool restartOnResume_ = false;
};

}  // namespace tide::services
