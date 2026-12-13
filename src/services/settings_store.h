// Live settings: the in-memory picture of 05 §7.2, persisted through the storage engine.
//
// Every reader (a view, the scheduler, an extractor) asks this object instead of reading the
// `setting` table, and every writer goes through set() so the schema is enforced once. The cache
// is filled from the database at startup and from the compiled-in defaults before that, so a
// value() call never returns an invalid QVariant for a key the schema knows.
//
// Persistence is asynchronous: set() validates, updates the cache, emits settingChanged on the
// caller's thread, and then queues the write on the Interactive lane. A failed write is reaped
// by waitForPendingWrites() (or the next set()), which restores the previous value and emits
// persistenceFailed — the store never keeps a live value the database rejected.
//
// This class is Qt6::Core only (no Gui, no Widgets): QKeySequence text stays a QString until
// CommandRegistry parses it (05 §7.2).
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

    // Startup load. Blocks on one Interactive read of the `setting` table: this runs before the
    // first window exists (05 §7.2), and afterwards every read is a hash lookup.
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
        QVariant previous;
        // Completes on the storage thread with the error message, empty on success.
        QFuture<QString> future;
    };

    // Reaps writes that have completed, reverting the ones that failed. Owning thread only.
    void reapFinishedWrites();

    tide::storage::StorageEngine& engine_;

    mutable QMutex mutex_;  // Guards values_ and lastError_.
    QHash<QString, QVariant> values_;
    QString lastError_;

    QVector<PendingWrite> pending_;  // Owning thread only.
};

}  // namespace tide::services
