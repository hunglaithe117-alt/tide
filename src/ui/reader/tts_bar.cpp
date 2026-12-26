#include "ui/reader/tts_bar.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMap>
#include <QMenu>
#include <QPainter>
#include <QPushButton>

#include "services/tts_controller.h"
#include "ui/theme.h"
#include "ui/widgets/buttons.h"

namespace tide::ui {
namespace {

QString speedText(double rate) {
    return QLocale().toString(rate, 'g', 3) + QChar(0x00D7);
}

QString languageName(const QString& code) {
    const QLocale locale(code);
    if (locale.language() == QLocale::C) return code;
    return QStringLiteral("%1 (%2)").arg(QLocale::languageToString(locale.language()),
                                         QLocale::territoryToString(locale.territory()));
}

}  // namespace

TtsBar::TtsBar(services::TtsController& tts, const ThemeManager* theme, QWidget* parent)
    : QWidget(parent), tts_(tts), theme_(theme),
      play_(new IconButton(Icon::Pause, tr("Pause"), theme, this)),
      stop_(new IconButton(Icon::Stop, tr("Stop"), theme, this)), title_(new QLabel(this)),
      speed_(new QPushButton(this)), voice_(new QPushButton(tr("Voice"), this)),
      speedMenu_(new QMenu(this)), voiceMenu_(new QMenu(this)) {
    speed_->setAccessibleName(tr("Speed"));
    speed_->setToolTip(tr("Speed"));
    speed_->setMenu(speedMenu_);
    voice_->setToolTip(tr("Voice"));
    voice_->setMenu(voiceMenu_);
    title_->setTextFormat(Qt::PlainText);
    // The title may be cut off, but must never widen the window.
    title_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(12, 8, 12, 6);
    layout->setSpacing(6);
    layout->addWidget(play_);
    layout->addWidget(stop_);
    layout->addWidget(title_, 1);
    layout->addWidget(speed_);
    layout->addWidget(voice_);

    connect(play_, &QAbstractButton::clicked, &tts_, &services::TtsController::togglePause);
    connect(stop_, &QAbstractButton::clicked, &tts_, &services::TtsController::stop);
    connect(speedMenu_, &QMenu::aboutToShow, this, &TtsBar::fillSpeeds);
    // Listing the installed voices takes a moment, so it waits until someone asks.
    connect(voiceMenu_, &QMenu::aboutToShow, this, &TtsBar::fillVoices);
    connect(&tts_, &services::TtsController::changed, this, &TtsBar::refresh);
    connect(&tts_, &services::TtsController::progressChanged, this,
            qOverload<>(&QWidget::update));
    if (theme_ != nullptr) connect(theme_, &ThemeManager::changed, this, &TtsBar::applyTheme);
    applyTheme();
    refresh();
}

void TtsBar::refresh() {
    const bool speaking = tts_.state() == platform::SpeechState::Speaking;
    play_->setIconKind(speaking ? Icon::Pause : Icon::Play);
    play_->setName(speaking ? tr("Pause") : tr("Resume"));
    title_->setText(tts_.title());
    title_->setToolTip(tts_.title().toHtmlEscaped());
    speed_->setText(speedText(tts_.rate()));
    setVisible(tts_.articleId().has_value());
    update();
}

void TtsBar::fillSpeeds() {
    speedMenu_->clear();
    for (const double rate : {0.75, 1.0, 1.25, 1.5, 1.75, 2.0, 2.5}) {
        QAction* action = speedMenu_->addAction(speedText(rate));
        action->setCheckable(true);
        action->setChecked(qFuzzyCompare(rate, tts_.rate()));
        connect(action, &QAction::triggered, this, [this, rate] { tts_.setRate(rate); });
    }
}

void TtsBar::fillVoices() {
    voiceMenu_->clear();
    const QString current = tts_.voice();
    const auto add = [&](QMenu* menu, const QString& name, const QString& identifier) {
        QAction* action = menu->addAction(name);
        action->setCheckable(true);
        action->setChecked(identifier == current);
        connect(action, &QAction::triggered, this, [this, identifier] { tts_.setVoice(identifier); });
    };
    // Empty, not null: the settings table refuses NULL.
    add(voiceMenu_, tr("System voice"), QStringLiteral(""));
    voiceMenu_->addSeparator();
    QMap<QString, QVector<platform::SpeechVoice>> byLanguage;
    const QVector<platform::SpeechVoice> voices = tts_.voices();
    for (const platform::SpeechVoice& voice : voices) {
        byLanguage[languageName(voice.language)].append(voice);
    }
    for (auto language = byLanguage.cbegin(); language != byLanguage.cend(); ++language) {
        QMenu* menu = voiceMenu_->addMenu(language.key());
        for (const platform::SpeechVoice& voice : *language) add(menu, voice.name, voice.identifier);
    }
}

void TtsBar::applyTheme() {
    title_->setStyleSheet(QStringLiteral("color: %1;").arg(themeOf(theme_).text.name()));
    update();
}

void TtsBar::paintEvent(QPaintEvent*) {
    const Theme& theme = themeOf(theme_);
    QPainter painter(this);
    painter.fillRect(rect(), theme.rail);
    painter.fillRect(0, 0, width(), 2, theme.border);
    painter.fillRect(QRectF(0, 0, width() * tts_.progress(), 2), theme.accent);
}

}  // namespace tide::ui
