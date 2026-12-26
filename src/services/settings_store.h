// In-memory settings, persisted through the storage engine.
//
// Read and write settings through this class, not the `setting` table, so the schema is enforced
// in one place. value() returns the schema default before load() has run.
//
// Persistence is asynchronous: set() validates, queues the write on the Interactive lane, updates
// the cache and emits settingChanged on the caller's thread. A failed write is reaped by
// waitForPendingWrites() (or the next set()), which restores the last value the database accepted and emits
// persistenceFailed, so the store never keeps a value the database rejected.
//
// Qt6::Core only (no Gui, no Widgets): QKeySequence values stay QStrings here.
#pragma once

#include <QFuture>
#include <QHash>
#include <QMutex>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>

#include "core/settings_schema.h"
#include "storage/storage_engine.h"

namespace tide::services {

class SettingsStore : public QObject {
    Q_OBJECT

public:
    // Lives on the caller's thread; `engine` must outlive the store and be started.
    explicit SettingsStore(tide::storage::StorageEngine& engine, QObject* parent = nullptr);
    ~SettingsStore() override;

    // Startup load. Blocks on one Interactive read of the `setting` table, so call it before the
    // first window exists.
    //
    // A persisted value that fails validation, or a key the schema no longer knows, keeps the
    // compiled-in default and is reported through lastError() rather than failing the load.
    bool load();

    // The live value. Safe from any thread; absent keys yield an invalid QVariant.
    QVariant value(const QString& key) const;
    bool contains(const QString& key) const;

    // Schema order, one entry per compiled-in key (including shortcuts.*).
    QStringList keys() const;

    // The message of the most recent validation or persistence failure; empty when the last
    // operation succeeded.
    QString lastError() const;

    // Validates against SettingsSchema, updates the cache, emits settingChanged, and queues the
    // write. Returns false and changes nothing for an unknown key or an out-of-range value.
    bool set(const QString& key, const QVariant& value);

    // Blocks until every queued write has run, then reports failures (reverting their values).
    // Shutdown and tests use it; the UI never does.
    void waitForPendingWrites();

signals:
    void settingChanged(const QString& key, const QVariant& value);
    void persistenceFailed(const QString& key, const QString& message);

private:
    struct PendingWrite {
        QString key;
        QVariant value;
        // Completes on the storage thread with the error message, empty on success.
        QFuture<QString> future;
    };

    // Reaps writes that have completed, reverting the ones that failed. Owning thread only.
    void reapFinishedWrites();

    tide::storage::StorageEngine& engine_;

    mutable QMutex mutex_;  // Guards values_ and lastError_.
    QHash<QString, QVariant> values_;
    QString lastError_;

    // Owning thread only.
    QVector<PendingWrite> pending_;      // Oldest first.
    QHash<QString, QVariant> persisted_;  // What the database holds.
};

}  // namespace tide::services
