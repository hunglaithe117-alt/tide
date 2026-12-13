// 05 §7.2 — SettingsStore: defaults before a load, persisted values after it, validation on
// write, live signals, and asynchronous persistence through StorageEngine (T1.5).
#include <catch2/catch_test_macros.hpp>

#include <QCoreApplication>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <chrono>
#include <future>
#include <optional>
#include <string>

#include "core/settings_schema.h"
#include "services/settings_store.h"
#include "storage/database.h"
#include "storage/migration_runner.h"
#include "storage/repositories/setting_repository.h"
#include "storage/repositories/statement.h"
#include "storage/storage_engine.h"
#include "storage/storage_priority.h"

using tide::services::SettingsStore;
using tide::storage::Database;
using tide::storage::MigrationRunner;
using tide::storage::SettingRepository;
using tide::storage::Statement;
using tide::storage::StorageContext;
using tide::storage::StorageEngine;
using tide::storage::StoragePriority;

namespace {

// QSignalSpy needs an application object; whichever TU asks first creates it (Qt allows one per
// process).
QCoreApplication* testApplication() {
    if (QCoreApplication::instance() == nullptr) {
        static int argumentCount = 1;
        static char applicationName[] = "tide_tests";
        static char* arguments[] = {applicationName, nullptr};
        static QCoreApplication application(argumentCount, arguments);
        Q_UNUSED(application);
    }
    return QCoreApplication::instance();
}

std::string startDetail(const std::optional<tide::storage::StorageError>& error) {
    return error.has_value() ? error->message.toStdString() : std::string{"<started>"};
}

// The storage engine opens a file; it does not migrate one (that is the startup path's job), so
// the test creates a migrated database first and then lets the engine open it.
QString migratedDatabase(const QTemporaryDir& dir) {
    const QString path = dir.filePath(QStringLiteral("tide.db"));
    tide::storage::StorageError error;
    auto db = Database::open(path, &error);
    INFO(error.message.toStdString());
    REQUIRE(db.has_value());
    const auto migrated = MigrationRunner(tide::storage::defaultMigrations()).run(*db);
    INFO(startDetail(migrated));
    REQUIRE(migrated == std::nullopt);
    REQUIRE(db->close() == std::nullopt);
    return path;
}

}  // namespace

TEST_CASE("test_settings_store_serves_schema_defaults_before_anything_is_persisted",
          "[settings_store]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    SettingsStore store(engine);
    REQUIRE(store.load());
    CHECK(store.lastError().isEmpty());
    CHECK(store.value(QStringLiteral("reading.font_size_px")).toInt() == 15);
    CHECK(store.value(QStringLiteral("reading.theme")).toString() == QStringLiteral("system"));
    CHECK(store.value(QStringLiteral("reading.line_height")).toDouble() == 1.55);
    CHECK(store.value(QStringLiteral("shortcuts.mark_read")).toString() == QStringLiteral("m"));
    // Every compiled-in key is present, including shortcuts the dialog has not touched.
    CHECK(store.keys().size() == tide::core::SettingsSchema::specs().size());
    CHECK(store.contains(QStringLiteral("reading.font_size_px")));
    CHECK(!store.contains(QStringLiteral("no.such.setting")));
    engine.close();
}

TEST_CASE("test_settings_store_persists_a_change_and_announces_it", "[settings_store]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = migratedDatabase(dir);
    StorageEngine engine(path);
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    SettingsStore store(engine);
    REQUIRE(store.load());
    QSignalSpy changed(&store, &SettingsStore::settingChanged);

    REQUIRE(store.set(QStringLiteral("reading.font_size_px"), 22));
    CHECK(store.value(QStringLiteral("reading.font_size_px")).toInt() == 22);
    REQUIRE(changed.count() == 1);
    const QList<QVariant> arguments = changed.takeFirst();
    CHECK(arguments.at(0).toString() == QStringLiteral("reading.font_size_px"));
    CHECK(arguments.at(1).toInt() == 22);

    // The write is queued on the storage lane; the next store to load must see it.
    store.waitForPendingWrites();
    CHECK(store.lastError().isEmpty());

    SettingsStore reopened(engine);
    REQUIRE(reopened.load());
    CHECK(reopened.value(QStringLiteral("reading.font_size_px")).toInt() == 22);
    // Everything else still comes from the schema defaults.
    CHECK(reopened.value(QStringLiteral("reading.theme")).toString() == QStringLiteral("system"));
    engine.close();
}

TEST_CASE("test_settings_store_rejects_an_out_of_range_value_without_persisting_it",
          "[settings_store]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    SettingsStore store(engine);
    REQUIRE(store.load());
    QSignalSpy changed(&store, &SettingsStore::settingChanged);

    // 05 §7.2 — reading.font_size_px is 12..28.
    CHECK(!store.set(QStringLiteral("reading.font_size_px"), 99));
    CHECK(store.value(QStringLiteral("reading.font_size_px")).toInt() == 15);
    CHECK(changed.count() == 0);
    CHECK(!store.lastError().isEmpty());

    CHECK(!store.set(QStringLiteral("reading.theme"), QStringLiteral("midnight")));
    CHECK(store.value(QStringLiteral("reading.theme")).toString() == QStringLiteral("system"));
    CHECK(changed.count() == 0);

    store.waitForPendingWrites();
    SettingsStore reopened(engine);
    REQUIRE(reopened.load());
    CHECK(reopened.value(QStringLiteral("reading.font_size_px")).toInt() == 15);
    CHECK(reopened.value(QStringLiteral("reading.theme")).toString() == QStringLiteral("system"));
    engine.close();
}

TEST_CASE("test_settings_store_falls_back_to_the_default_for_a_corrupt_persisted_value",
          "[settings_store]") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    auto written = engine.submit(StoragePriority::Interactive, [](StorageContext& context) {
        SettingRepository settings(context.db);
        return settings.set(QStringLiteral("reading.font_size_px"), QStringLiteral("banana"));
    });
    written.waitForFinished();
    REQUIRE(written.result() == std::nullopt);

    SettingsStore store(engine);
    // A corrupted row is a reported problem, not a failed load: the app still starts.
    CHECK(store.load());
    CHECK(store.value(QStringLiteral("reading.font_size_px")).toInt() == 15);
    CHECK(!store.lastError().isEmpty());
    CHECK(store.lastError().contains(QStringLiteral("reading.font_size_px")));
    engine.close();
}

TEST_CASE("test_settings_store_reentrant_set_from_a_change_handler_keeps_the_reaper_consistent",
          "[settings_store]") {
    testApplication();
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    StorageEngine engine(migratedDatabase(dir));
    const auto started = engine.start();
    INFO(startDetail(started));
    REQUIRE(started == std::nullopt);

    SettingsStore store(engine);
    REQUIRE(store.load());

    // A rejected write is the only path that reverts a value, and the revert is emitted from
    // inside the pending-write pass. Dropping the table makes every write fail while leaving the
    // store's schema and cache intact.
    auto dropped = engine.submit(StoragePriority::Interactive, [](StorageContext& context) {
        Statement statement(context.db, "DROP TABLE setting;", "test drop setting");
        if (auto failure = statement.failure()) {
            return failure;
        }
        bool row = false;
        return statement.step(&row);
    });
    dropped.waitForFinished();
    REQUIRE(dropped.result() == std::nullopt);

    // set() reaps eagerly, so the lane is held until all three writes are queued: the pass below
    // must then process three finished entries, which is the state that lets a re-entrant set()
    // shrink the vector under the loop.
    std::promise<void> releaseWrites;
    const std::shared_future<void> gate = releaseWrites.get_future().share();
    auto blocker = engine.submit(StoragePriority::Interactive, [gate](StorageContext&) {
        gate.wait_for(std::chrono::seconds{10});
        return 0;
    });

    REQUIRE(store.set(QStringLiteral("reading.theme"), QStringLiteral("dark")));
    REQUIRE(store.set(QStringLiteral("reading.line_height"), 1.7));
    REQUIRE(store.set(QStringLiteral("reading.font_size_px"), 20));

    releaseWrites.set_value();
    blocker.waitForFinished();

    // A command behind them on the same lane guarantees the three writes have completed, so the
    // pass below sees three finished entries and the handler re-enters on the first emission.
    auto barrier = engine.submit(StoragePriority::Interactive, [](StorageContext&) { return 0; });
    barrier.waitForFinished();

    bool reentered = false;
    QObject::connect(&store, &SettingsStore::settingChanged,
                     [&store, &reentered](const QString& key, const QVariant& value) {
                         // The revert of font_size_px is emitted by the reaper; a set() from this
                         // slot is the re-entrancy the pending list has to survive.
                         if (reentered || key != QStringLiteral("reading.font_size_px") ||
                             value.toInt() != 15) {
                             return;
                         }
                         reentered = true;
                         store.set(QStringLiteral("reading.theme"), QStringLiteral("dark"));
                     });

    store.waitForPendingWrites();

    CHECK(reentered);
    // Every rejected write reverted its key, including the one the re-entrant slot queued.
    CHECK(store.value(QStringLiteral("reading.font_size_px")).toInt() == 15);
    CHECK(store.value(QStringLiteral("reading.line_height")).toDouble() == 1.55);
    CHECK(store.value(QStringLiteral("reading.theme")).toString() == QStringLiteral("system"));
    CHECK(store.value(QStringLiteral("reading.max_width_px")).toInt() == 720);
    CHECK(!store.lastError().isEmpty());
    engine.close();
}
