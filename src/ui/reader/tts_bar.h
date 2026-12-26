// Playback controls: pause, stop, speed, voice and progress. Shown only while something plays.
#pragma once

#include <QWidget>

class QLabel;
class QMenu;
class QPushButton;

namespace tide::services {
class TtsController;
}

namespace tide::ui {

class IconButton;
class ThemeManager;

class TtsBar : public QWidget {
    Q_OBJECT

public:
    TtsBar(services::TtsController& tts, const ThemeManager* theme, QWidget* parent = nullptr);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void refresh();
    void applyTheme();
    void fillSpeeds();
    void fillVoices();

    services::TtsController& tts_;
    const ThemeManager* theme_;
    IconButton* play_;
    IconButton* stop_;
    QLabel* title_;
    QPushButton* speed_;
    QPushButton* voice_;
    QMenu* speedMenu_;
    QMenu* voiceMenu_;
};

}  // namespace tide::ui
