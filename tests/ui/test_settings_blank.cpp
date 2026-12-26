// Settings whose chosen value is "nothing": the system voice, a cleared shortcut, an emptied field.
// Each must stay chosen once the write reaches the database.
#include <catch2/catch_test_macros.hpp>

#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>

#include "core/settings_schema.h"
#include "platform/interfaces/speech_bridge.h"
#include "services/tts_controller.h"
#include "ui/app_context.h"
#include "ui/settings/settings_page.h"
#include "ui/ui_test_support.h"

using namespace tide;
using test::settle;

namespace {

class OneVoice final : public platform::ISpeechBridge {
public:
    QVector<platform::SpeechVoice> availableVoices() const override {
        return {{QStringLiteral("en.ava"), QStringLiteral("Ava"), QStringLiteral("en-US")}};
    }
    void speak(const QString&, const QString&, float) override {}
    void pause() override {}
    void resume() override {}
    void stop() override {}
    platform::SpeechState state() const override { return platform::SpeechState::Stopped; }
};

struct Fixture {
    test::StorageFixture storage;
    OneVoice speech;
    services::TtsController tts{speech, storage.settings()};

    ui::AppContext context() {
        ui::AppContext context;
        context.engine = &storage.engine();
        context.settings = &storage.settings();
        context.tts = &tts;
        return context;
    }

    // What the setting is after the write has succeeded or been refused.
    QString stored(const QString& key) {
        storage.settings().waitForPendingWrites();
        settle(storage);
        return storage.settings().value(key).toString();
    }
};

}  // namespace

TEST_CASE("the system voice can be chosen again in settings", "[settings_blank]") {
    Fixture f;
    ui::SettingsPage page(f.context());
    auto* voice = page.findChild<QComboBox*>(QStringLiteral("tts.voice"));
    REQUIRE(voice != nullptr);
    const auto choose = [&](const QString& label) {
        const int index = voice->findText(label);
        REQUIRE(index >= 0);
        voice->setCurrentIndex(index);
        emit voice->activated(index);
    };

    choose(QStringLiteral("Ava (en-US)"));
    CHECK(f.stored(QStringLiteral("tts.voice")) == "en.ava");
    choose(QStringLiteral("System voice"));
    CHECK(f.stored(QStringLiteral("tts.voice")) == "");
    CHECK(voice->currentText() == "System voice");
}

TEST_CASE("a cleared shortcut stays cleared", "[settings_blank]") {
    Fixture f;
    QString command;
    for (const core::ShortcutDefault& def : core::SettingsSchema::shortcutDefaults()) {
        if (!def.sequence.isEmpty()) {
            command = def.commandId;
            break;
        }
    }
    const QString key = core::SettingsSchema::shortcutKey(command);
    ui::SettingsPage page(f.context());
    page.openSection(QStringLiteral("shortcuts"));
    auto* edit = page.findChild<QWidget*>(QStringLiteral("shortcut.") + command);
    REQUIRE(edit != nullptr);
    QPushButton* clear = nullptr;
    for (QPushButton* button : edit->parentWidget()->findChildren<QPushButton*>()) {
        clear = button;
    }
    REQUIRE(clear != nullptr);
    clear->click();
    CHECK(f.stored(key) == "");
}

TEST_CASE("an emptied text setting stays empty", "[settings_blank]") {
    Fixture f;
    const QString key = QStringLiteral("ai.target_language");
    ui::SettingsPage page(f.context());
    page.openSection(QStringLiteral("ai"));
    auto* field = page.findChild<QLineEdit*>(key);
    REQUIRE(field != nullptr);
    field->setText(QStringLiteral("vi"));
    emit field->editingFinished();
    CHECK(f.stored(key) == "vi");
    field->setText(QString());
    emit field->editingFinished();
    CHECK(f.stored(key) == "");
    CHECK(field->text() == "");
}
