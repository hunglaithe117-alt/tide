// The settings pages for what leaves the app: integrations, publishing, sync and AI.
#include <catch2/catch_test_macros.hpp>

#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTemporaryDir>

#include "net/http_fetcher.h"
#include "platform/interfaces/keychain_bridge.h"
#include "services/outbox_worker.h"
#include "services/publish_service.h"
#include "services/sync_service.h"
#include "storage/repositories/outbox_repository.h"
#include "storage/repositories/sync_repository.h"
#include "ui/settings/advanced_sections.h"
#include "ui/ui_test_support.h"

using namespace tide;
using test::waitUntil;

namespace {

class MemoryKeychain final : public platform::IKeychainBridge {
public:
    bool setSecret(const QString& key, const QString& secret, QString*) override {
        secrets.insert(key, secret);
        return true;
    }
    std::optional<QString> getSecret(const QString& key, QString*) const override {
        if (!secrets.contains(key)) return std::nullopt;
        return secrets.value(key);
    }
    bool deleteSecret(const QString& key, QString*) override {
        secrets.remove(key);
        return true;
    }
    QHash<QString, QString> secrets;
};

struct Outbound {
    test::StorageFixture storage;
    net::HttpFetcher fetcher;
    MemoryKeychain keychain;
    services::OutboxWorker outbox{storage.engine(), fetcher, storage.settings(), &keychain};
    services::PublishService publish{storage.engine()};
    services::SyncService sync{storage.engine(), fetcher, storage.settings(), &keychain};

    ui::SettingBinder binder{&storage.settings(), nullptr, nullptr};

    ui::AppContext context() {
        ui::AppContext context;
        context.engine = &storage.engine();
        context.settings = &storage.settings();
        context.outbox = &outbox;
        context.publish = &publish;
        context.sync = &sync;
        context.keychain = &keychain;
        return context;
    }
};

template <typename T>
T* child(const QWidget& page, const char* name) {
    T* found = page.findChild<T*>(QLatin1String(name));
    REQUIRE(found != nullptr);
    return found;
}

void type(const QWidget& page, const char* name, const QString& text) {
    child<QLineEdit>(page, name)->setText(text);
}

void press(const QWidget& page, const char* name) {
    auto* button = child<QPushButton>(page, name);
    REQUIRE(button->isEnabled());
    button->click();
}

void choose(const QWidget& page, const char* name, const QString& text) {
    auto* box = child<QComboBox>(page, name);
    const int index = box->findText(text);
    REQUIRE(index >= 0);
    box->setCurrentIndex(index);
}

QString status(const QWidget& page, const char* name) { return child<QLabel>(page, name)->text(); }

}  // namespace

TEST_CASE("an integration target is added, edited and deleted", "[settings_outbound]") {
    Outbound f;
    ui::IntegrationsSection page(f.context());
    auto* list = child<QListWidget>(page, "integrations.targets");

    type(page, "integrations.name", QStringLiteral("Team"));
    choose(page, "integrations.kind", QStringLiteral("Webhook"));
    type(page, "integrations.secret",
         QStringLiteral("https://hooks.example.invalid/T000/SECRETPATH"));
    type(page, "integrations.signingKey", QStringLiteral("SECRETKEY"));
    press(page, "integrations.save");

    REQUIRE(list->count() == 1);
    CHECK(list->item(0)->text().contains(QStringLiteral("hooks.example.invalid")));
    CHECK_FALSE(list->item(0)->text().contains(QStringLiteral("SECRET")));
    CHECK(f.keychain.secrets.size() == 2);
    CHECK_FALSE(f.storage.settings()
                    .value(QStringLiteral("integrations.targets"))
                    .toString()
                    .contains(QStringLiteral("SECRET")));
    CHECK(child<QLineEdit>(page, "integrations.secret")->text().isEmpty());

    list->setCurrentRow(0);
    press(page, "integrations.edit");
    // Saved secrets are never put back into the form.
    CHECK(child<QLineEdit>(page, "integrations.secret")->text().isEmpty());
    CHECK(child<QLineEdit>(page, "integrations.signingKey")->text().isEmpty());
    type(page, "integrations.name", QStringLiteral("Renamed"));
    press(page, "integrations.save");
    REQUIRE(f.outbox.targets().size() == 1);
    CHECK(f.outbox.targets()[0].id == "team");
    CHECK(f.outbox.targets()[0].name == "Renamed");
    CHECK(f.keychain.secrets.size() == 2);

    list->setCurrentRow(0);
    const auto seen = test::onNextDialog(
        [](QWidget* dialog) { CHECK(test::clickButton(dialog, QStringLiteral("Delete"))); });
    press(page, "integrations.delete");
    CHECK(*seen);
    CHECK(f.outbox.targets().isEmpty());
    CHECK(f.keychain.secrets.isEmpty());
    CHECK(list->count() == 0);
}

TEST_CASE("the localhost switch decides whether an http webhook is accepted",
          "[settings_outbound]") {
    Outbound f;
    f.storage.settings().set(QStringLiteral("network.allow_local_feeds"), true);
    ui::IntegrationsSection page(f.context());
    type(page, "integrations.name", QStringLiteral("Local"));
    type(page, "integrations.secret", QStringLiteral("http://127.0.0.1:9/hook"));
    press(page, "integrations.save");
    CHECK(status(page, "integrations.status").contains(QStringLiteral("https://")));
    CHECK(f.outbox.targets().isEmpty());

    child<QAbstractButton>(page, "integrations.localhost")->setChecked(true);
    press(page, "integrations.save");
    REQUIRE(f.outbox.targets().size() == 1);
    CHECK(f.outbox.targets()[0].allowLocalhost);
}

TEST_CASE("a failed delivery can be retried or discarded", "[settings_outbound]") {
    Outbound f;
    f.storage.run([](storage::StorageContext& ctx) {
        storage::OutboxRepository repo(ctx.db);
        for (const char* title : {"First", "Second"}) {
            storage::OutboxRow row;
            row.kind = QStringLiteral("webhook");
            row.targetKey = QStringLiteral("gone");
            row.payloadJson =
                QStringLiteral("{\"article\":{\"title\":\"%1\"}}").arg(QLatin1String(title));
            test::StorageFixture::check(repo.insert(row, &row.id));
            row.dead = true;
            row.attempts = 4;
            row.lastError = QStringLiteral("HTTP 500");
            test::StorageFixture::check(repo.recordFailure(row));
        }
        return true;
    });
    ui::IntegrationsSection page(f.context());
    auto* list = child<QListWidget>(page, "integrations.failed");
    REQUIRE(waitUntil([&] { return list->count() == 2; }));
    CHECK(list->item(0)->text().contains(QStringLiteral("HTTP 500")));
    CHECK_FALSE(child<QPushButton>(page, "integrations.retry")->isEnabled());

    list->setCurrentRow(0);
    press(page, "integrations.retry");
    REQUIRE(waitUntil([&] { return list->count() == 1; }));
    CHECK(test::countRows(f.storage, "SELECT count(*) FROM outbox WHERE status = 'pending'") == 1);

    list->setCurrentRow(0);
    press(page, "integrations.discard");
    REQUIRE(waitUntil([&] { return list->count() == 0; }));
    CHECK(test::countRows(f.storage, "SELECT count(*) FROM outbox") == 1);
}

TEST_CASE("a publish target is added, edited, published and deleted", "[settings_outbound]") {
    Outbound f;
    const qint64 feed = test::addFeed(f.storage, QStringLiteral("Daily"));
    const qint64 article = test::addArticle(f.storage, feed, {QStringLiteral("Tagged"), 1000});
    test::addArticle(f.storage, feed, {QStringLiteral("Untagged"), 2000});
    test::attachTag(f.storage, article, test::addTag(f.storage, QStringLiteral("keep")));
    QTemporaryDir out;

    ui::PublishingSection page(f.context());
    auto* list = child<QListWidget>(page, "publishing.targets");
    type(page, "publishing.name", QStringLiteral("Kept"));
    type(page, "publishing.folder", QStringLiteral("relative"));
    press(page, "publishing.save");
    CHECK(status(page, "publishing.status").contains(QStringLiteral("absolute")));

    choose(page, "publishing.source", QStringLiteral("A tag"));
    REQUIRE(waitUntil(
        [&] { return child<QComboBox>(page, "publishing.item")->findText("keep") >= 0; }));
    choose(page, "publishing.item", QStringLiteral("keep"));
    choose(page, "publishing.format", QStringLiteral("RSS only"));
    choose(page, "publishing.max", QStringLiteral("25"));
    type(page, "publishing.folder", out.path());
    press(page, "publishing.save");
    REQUIRE(waitUntil([&] {
        return status(page, "publishing.status").contains(QStringLiteral("Published 1"));
    }));
    CHECK(QDir(out.path()).entryList(QDir::Files) == QStringList{"feed.xml"});
    REQUIRE(waitUntil([&] { return list->count() == 1; }));
    CHECK(list->item(0)->text().contains(QStringLiteral("Tag keep")));

    type(page, "publishing.name", QStringLiteral("kept"));
    type(page, "publishing.folder", out.path());
    press(page, "publishing.save");
    CHECK(status(page, "publishing.status").contains(QStringLiteral("already has this title")));
    type(page, "publishing.name", QString());

    list->setCurrentRow(0);
    press(page, "publishing.edit");
    CHECK(child<QLineEdit>(page, "publishing.folder")->text() == out.path());
    CHECK(child<QComboBox>(page, "publishing.item")->currentText() == "keep");
    CHECK(child<QComboBox>(page, "publishing.max")->currentData().toInt() == 25);
    choose(page, "publishing.source", QStringLiteral("All articles"));
    choose(page, "publishing.mode", QStringLiteral("Only when I ask"));
    press(page, "publishing.save");
    REQUIRE(waitUntil([&] {
        return status(page, "publishing.status").contains(QStringLiteral("Published 2"));
    }));
    const auto targets = [&] {
        auto future = f.publish.targets();
        REQUIRE(waitUntil([&] { return future.isFinished(); }));
        return future.result();
    };
    REQUIRE(targets().size() == 1);
    CHECK(targets()[0].refresh == storage::PublishTarget::Refresh::Manual);

    REQUIRE(QFile::remove(out.filePath(QStringLiteral("feed.xml"))));
    REQUIRE(waitUntil([&] { return list->count() == 1; }));
    list->setCurrentRow(0);
    press(page, "publishing.publishNow");
    REQUIRE(waitUntil([&] { return QFile::exists(out.filePath(QStringLiteral("feed.xml"))); }));

    REQUIRE(waitUntil([&] { return list->count() == 1; }));
    list->setCurrentRow(0);
    const auto seen = test::onNextDialog(
        [](QWidget* dialog) { CHECK(test::clickButton(dialog, QStringLiteral("Delete"))); });
    press(page, "publishing.delete");
    CHECK(*seen);
    REQUIRE(waitUntil([&] { return list->count() == 0; }));
    CHECK(targets().isEmpty());
    CHECK(QFile::exists(out.filePath(QStringLiteral("feed.xml"))));
}

TEST_CASE("the sync page shows where sync stands", "[settings_outbound]") {
    Outbound f;
    {
        ui::SyncSection page(f.context(), f.binder);
        test::settle(f.storage);
        CHECK_FALSE(child<QPushButton>(page, "sync.now")->isEnabled());

        type(page, "sync.url", QStringLiteral("http://rss.example.invalid"));
        type(page, "sync.user", QStringLiteral("alice"));
        type(page, "sync.password", QStringLiteral("pw"));
        press(page, "sync.connect");
        CHECK(status(page, "sync.status").contains(QStringLiteral("unencrypted")));
        CHECK(f.keychain.secrets.isEmpty());
    }

    f.storage.settings().set(QStringLiteral("sync.backend"), QStringLiteral("freshrss"));
    f.storage.run([](storage::StorageContext& ctx) {
        storage::SyncRepository repo(ctx.db);
        test::StorageFixture::check(
            repo.setValue(QStringLiteral("last_success"), QStringLiteral("1798000000")));
        test::StorageFixture::check(
            repo.setValue(QStringLiteral("last_error"), QStringLiteral("Server not found")));
        return true;
    });
    ui::SyncSection page(f.context(), f.binder);
    auto* error = child<ui::SettingsRow>(page, "sync.lastError");
    REQUIRE(waitUntil([&] { return error->detail() == QStringLiteral("Server not found"); }));
    CHECK(child<ui::SettingsRow>(page, "sync.lastSynced")->detail() != "Never");
    CHECK(child<ui::SettingsRow>(page, "sync.pending")->detail() == "0");
    CHECK(child<QPushButton>(page, "sync.now")->isEnabled());
}

TEST_CASE("the AI page says that titles and text are sent", "[settings_outbound]") {
    Outbound f;
    ui::AiSection page(f.context(), f.binder);
    bool said = false;
    for (const QLabel* label : page.findChildren<QLabel*>()) {
        said = said || label->text().contains(QStringLiteral("article titles and text are sent"));
    }
    CHECK(said);
}
