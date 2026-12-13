// 06 §6 — Listen (TTS) via AVSpeechSynthesizer; QtTextToSpeech is absent from qtbase.
#pragma once

#include <QObject>
#include <QString>
#include <QVector>

namespace tide::platform {

struct SpeechVoice {
    QString identifier;
    QString name;
    QString language;  // BCP-47, e.g. "en-US"
};

enum class SpeechState { Stopped, Speaking, Paused };

class ISpeechBridge : public QObject {
    Q_OBJECT

public:
    ~ISpeechBridge() override = default;

    virtual QVector<SpeechVoice> availableVoices() const = 0;
    virtual void speak(const QString& plainText, const QString& voiceId, float rate) = 0;
    virtual void pause() = 0;
    virtual void resume() = 0;
    virtual void stop() = 0;
    virtual SpeechState state() const = 0;

signals:
    void stateChanged(SpeechState state);
    void progressChanged(int charOffset, int charLength);
    void finished();
};

}  // namespace tide::platform
