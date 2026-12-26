// TtsBar over a real TtsController and a silent stand-in for the speech engine.
#include <catch2/catch_test_macros.hpp>

#include <QAction>
#include <QImage>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QVBoxLayout>

#include "platform/interfaces/speech_bridge.h"
#include "services/tts_controller.h"
#include "ui/reader/tts_bar.h"
#include "ui/theme.h"
#include "ui/ui_test_support.h"
#include "ui/widgets/buttons.h"

using namespace tide;
using platform::SpeechState;
using services::TtsController;

namespace {

// Speaks nothing. Like the macOS bridge, replacing speech reports no state change.
class SilentSpeech final : public platform::ISpeechBridge {
public:
    QVector<platform::SpeechVoice> availableVoices() const override {
        ++listed;
        return {{QStringLiteral("vi.linh"), QStringLiteral("Linh"), QStringLiteral("vi-VN")},
                {QStringLiteral("en.sam"), QStringLiteral("Sam"), QStringLiteral("en-US")},
                {QStringLiteral("en.ava"), QStringLiteral("Ava"), QStringLiteral("en-US")}};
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
        if (state_ == SpeechState::Paused) set(SpeechState::Speaking);
    }
    void stop() override { set(SpeechState::Stopped); }
    SpeechState state() const override { return state_; }

    void reach(int offset) { emit progressChanged(offset, 1); }
    void end() {
        set(SpeechState::Stopped);
        emit finished();
    }

    mutable int listed = 0;
    QStringList spoken;
    QString lastVoice;
    float lastRate = 0.0F;

private:
    void set(SpeechState state) {
        if (state == state_) return;
        state_ = state;
        emit stateChanged(state);
    }
    SpeechState state_ = SpeechState::Stopped;
};

struct Player {
    test::StorageFixture storage;
    SilentSpeech speech;
    TtsController tts{speech, storage.settings()};
    QWidget host;
    ui::TtsBar bar{tts, nullptr, &host};

    Player() {
        auto* layout = new QVBoxLayout(&host);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(&bar);
        layout->addStretch();
        host.resize(500, 200);
        host.show();
    }
    ~Player() { bar.setParent(nullptr); }  // A member, not the host's to delete.

    bool play(const QString& title = QStringLiteral("A story")) {
        return tts.play(7, title, QStringLiteral("0123456789"));
    }

    ui::IconButton* icon(ui::Icon kind) const {
        for (ui::IconButton* button : bar.findChildren<ui::IconButton*>()) {
            if (button->iconKind() == kind) return button;
        }
        return nullptr;
    }
    ui::IconButton* named(const QString& name) const {
        for (ui::IconButton* button : bar.findChildren<ui::IconButton*>()) {
            if (button->accessibleName() == name) return button;
        }
        return nullptr;
    }
    QPushButton* button(const QString& accessibleName, const QString& text = {}) const {
        for (QPushButton* candidate : bar.findChildren<QPushButton*>()) {
            if (!accessibleName.isEmpty() ? candidate->accessibleName() == accessibleName
                                          : candidate->text() == text) {
                return candidate;
            }
        }
        return nullptr;
    }
    QPushButton* speed() const { return button(QStringLiteral("Speed")); }
    QPushButton* voice() const { return button({}, QStringLiteral("Voice")); }
    QLabel* title() const { return bar.findChild<QLabel*>(); }
};

// Opens a button's menu, as a click would, and returns it closed again but filled.
QMenu* open(QPushButton* button) {
    QMenu* menu = button->menu();
    menu->popup(QPoint(0, 0));
    menu->hide();
    return menu;
}

QAction* entry(QMenu* menu, const QString& text) {
    for (QAction* action : menu->actions()) {
        if (action->text() == text) return action;
        if (action->menu() != nullptr) {
            if (QAction* found = entry(action->menu(), text)) return found;
        }
    }
    return nullptr;
}

QStringList checked(QMenu* menu) {
    QStringList out;
    for (QAction* action : menu->actions()) {
        if (action->isChecked()) out << action->text();
        if (action->menu() != nullptr) out << checked(action->menu());
    }
    return out;
}

QString times(double rate) { return QLocale().toString(rate, 'g', 3) + QChar(0x00D7); }

}  // namespace

TEST_CASE("the bar is there only while an article is being read", "[tts_bar]") {
    Player player;
    CHECK_FALSE(player.bar.isVisible());
    REQUIRE(player.play());
    CHECK(player.bar.isVisible());
    CHECK(player.title()->text() == "A story");

    player.tts.togglePause();
    CHECK(player.bar.isVisible());  // Paused is still being read.
    player.tts.stop();
    CHECK_FALSE(player.bar.isVisible());

    REQUIRE(player.play());
    player.speech.end();
    CHECK_FALSE(player.bar.isVisible());

    // Text that cannot be read shows nothing.
    CHECK_FALSE(player.tts.play(8, QStringLiteral("Empty"), QStringLiteral("  ")));
    CHECK_FALSE(player.bar.isVisible());
}

TEST_CASE("a bar made while something plays shows it at once", "[tts_bar]") {
    Player player;
    REQUIRE(player.play());
    QWidget host;
    host.resize(400, 100);
    ui::TtsBar late(player.tts, nullptr, &host);
    host.show();
    CHECK(late.isVisible());
    CHECK(late.findChild<QLabel*>()->text() == "A story");
}

TEST_CASE("pause and stop buttons drive the speech and rename themselves", "[tts_bar]") {
    Player player;
    REQUIRE(player.play());
    ui::IconButton* toggle = player.named(QStringLiteral("Pause"));
    REQUIRE(toggle != nullptr);
    CHECK(toggle->iconKind() == ui::Icon::Pause);

    QTest::mouseClick(toggle, Qt::LeftButton);
    CHECK(player.speech.state() == SpeechState::Paused);
    CHECK(toggle->accessibleName() == "Resume");
    CHECK(toggle->toolTip() == "Resume");
    CHECK(toggle->iconKind() == ui::Icon::Play);

    QTest::mouseClick(toggle, Qt::LeftButton);
    CHECK(player.speech.state() == SpeechState::Speaking);
    CHECK(toggle->accessibleName() == "Pause");

    ui::IconButton* stop = player.named(QStringLiteral("Stop"));
    REQUIRE(stop != nullptr);
    QTest::mouseClick(stop, Qt::LeftButton);
    CHECK(player.speech.state() == SpeechState::Stopped);
    CHECK_FALSE(player.tts.articleId().has_value());
    CHECK_FALSE(player.bar.isVisible());
}

TEST_CASE("the speed menu shows the current speed and changes it", "[tts_bar]") {
    Player player;
    REQUIRE(player.play());
    CHECK(player.speed()->text() == times(1.0));

    QMenu* menu = open(player.speed());
    CHECK(menu->actions().size() == 7);
    CHECK(checked(menu) == QStringList{times(1.0)});
    REQUIRE(entry(menu, times(1.5)) != nullptr);
    entry(menu, times(1.5))->trigger();

    CHECK(player.tts.rate() == 1.5);
    CHECK(player.speech.lastRate == 1.5F);
    CHECK(player.speed()->text() == times(1.5));
    CHECK(player.storage.settings().value(QStringLiteral("tts.rate")).toDouble() == 1.5);
    menu = open(player.speed());
    CHECK(menu->actions().size() == 7);  // Refilled, not appended to.
    CHECK(checked(menu) == QStringList{times(1.5)});

    player.tts.setRate(2.0);  // Changed elsewhere.
    CHECK(player.speed()->text() == times(2.0));
}

TEST_CASE("the voice menu groups voices by language and lists them only when asked",
          "[tts_bar]") {
    Player player;
    REQUIRE(player.play());
    CHECK(player.speech.listed == 0);

    QMenu* menu = open(player.voice());
    CHECK(checked(menu) == QStringList{"System voice"});
    QStringList languages;
    for (QAction* action : menu->actions()) {
        if (action->menu() != nullptr) languages << action->text();
    }
    REQUIRE(languages.size() == 2);
    CHECK(languages.at(0).startsWith("English"));
    CHECK(languages.at(1).startsWith("Vietnamese"));
    REQUIRE(entry(menu, QStringLiteral("Ava")) != nullptr);
    entry(menu, QStringLiteral("Ava"))->trigger();

    CHECK(player.tts.voice() == "en.ava");
    CHECK(player.speech.lastVoice == "en.ava");
    menu = open(player.voice());
    CHECK(checked(menu) == QStringList{"Ava"});
    entry(menu, QStringLiteral("System voice"))->trigger();
    player.storage.settings().waitForPendingWrites();  // A refused write would undo it.
    CHECK(player.tts.voice().isEmpty());
}

TEST_CASE("a feed's title is shown as plain text and never widens the window", "[tts_bar]") {
    Player player;
    REQUIRE(player.play());
    const int narrow = player.bar.minimumSizeHint().width();

    const QString hostile = QStringLiteral("<img src=x>") + QString(400, QLatin1Char('w'));
    REQUIRE(player.tts.play(9, hostile, QStringLiteral("text")));
    CHECK(player.title()->textFormat() == Qt::PlainText);
    CHECK(player.title()->text() == hostile);
    CHECK(player.title()->toolTip().startsWith("&lt;img"));
    CHECK(player.bar.minimumSizeHint().width() == narrow);
    QCoreApplication::processEvents();
    CHECK(player.host.width() == 500);
}

TEST_CASE("the line along the top shows how far the reading is", "[tts_bar]") {
    Player player;
    REQUIRE(player.play());
    const ui::Theme theme = ui::Theme::light();
    const auto filled = [&] {
        const QImage image = player.bar.grab().toImage();
        int x = 0;
        while (x < image.width() && image.pixelColor(x, 0) == theme.accent) ++x;
        return static_cast<double>(x) / image.width();
    };
    CHECK(filled() == 0.0);
    player.speech.reach(5);
    CHECK(std::abs(filled() - 0.5) < 0.02);
    player.speech.reach(9);
    CHECK(std::abs(filled() - 0.9) < 0.02);
}
