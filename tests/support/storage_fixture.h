// A migrated database in a temporary directory, with a running StorageEngine and loaded settings.
#pragma once

#include <QTemporaryDir>

#include <memory>
#include <stdexcept>
#include <utility>

#include "core/url.h"
#include "services/settings_store.h"
#include "storage/database.h"
#include "storage/migration_runner.h"
#include "storage/repositories/feed_repository.h"
#include "storage/storage_engine.h"

namespace tide::test {

class StorageFixture {
public:
    StorageFixture() {
        const QString path = dir_.filePath(QStringLiteral("tide.db"));
        {
            storage::StorageError error;
            auto db = storage::openMigrated(path, &error);
            if (!db) throw std::runtime_error(error.message.toStdString());
            check(db->close());
        }
        engine_ = std::make_unique<storage::StorageEngine>(path);
        check(engine_->start());
        settings_ = std::make_unique<services::SettingsStore>(*engine_);
        settings_->load();
    }
    ~StorageFixture() {
        settings_.reset();
        engine_->close();
    }

    storage::StorageEngine& engine() { return *engine_; }
    services::SettingsStore& settings() { return *settings_; }
    QString filePath(const QString& name) const { return dir_.filePath(name); }

    // Runs `fn(StorageContext&)` on the storage thread and returns its result.
    template <typename Fn>
    auto run(Fn&& fn) {
        auto future = engine_->submit(storage::StoragePriority::Interactive, std::forward<Fn>(fn));
        future.waitForFinished();
        return future.result();
    }

    qint64 addFeed(Feed feed) {
        if (feed.urlKey.isEmpty()) feed.urlKey = core::canonicalUrlKey(feed.url);
        if (feed.title.isEmpty()) feed.title = QStringLiteral("Feed");
        return run([&](storage::StorageContext& context) {
            qint64 id = 0;
            check(storage::FeedRepository(context.db).insert(feed, &id));
            return id;
        });
    }

    Feed feed(qint64 id) {
        return run([&](storage::StorageContext& context) {
            Feed feed;
            bool found = false;
            check(storage::FeedRepository(context.db).get(id, &feed, &found));
            if (!found) throw std::runtime_error("no such feed");
            return feed;
        });
    }

    static void check(const std::optional<storage::StorageError>& error) {
        if (error) throw std::runtime_error(error->message.toStdString());
    }

private:
    QTemporaryDir dir_;
    std::unique_ptr<storage::StorageEngine> engine_;
    std::unique_ptr<services::SettingsStore> settings_;
};

}  // namespace tide::test
