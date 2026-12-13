#include "services/settings_store.h"

#include <QMutexLocker>

#include <optional>
#include <utility>

#include "storage/repositories/setting_repository.h"
#include "storage/storage_context.h"

namespace tide::services {
namespace {

using tide::core::SettingSpec;
using tide::core::SettingType;
using tide::core::SettingsSchema;
using tide::core::SettingValidation;

// What the storage-thread half of load() hands back: the raw persisted rows, or the message of
// the one read that failed. A struct rather than a string payload so nothing has to be unescaped.
struct LoadResult {
    QHash<QString, QString> rows;
    QString error;
};

// 05 §7.2 stores typed values as their JSON text. Strings and enums are stored unquoted: that is
// the form SettingsSchema::validate() accepts for a persisted value, and it keeps the column
// readable. Numbers and booleans are their own JSON scalar text.
QString encodeValue(const SettingSpec& spec, const QVariant& value) {
    switch (spec.type) {
        case SettingType::Bool:
            return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
        case SettingType::Int:
            return QString::number(value.toInt());
        case SettingType::Double:
            return QString::number(value.toDouble(), 'g', 17);
        case SettingType::String:
        case SettingType::Enum:
            return value.toString();
    }
    return value.toString();
}

// The inverse of encodeValue. A value that no longer parses is returned as the raw text and left
// for validate() to reject, which is what makes a corrupted row visible instead of silent.
QVariant decodeValue(const SettingSpec& spec, const QString& text) {
    switch (spec.type) {
        case SettingType::Bool: {
            const QString lower = text.trimmed().toLower();
            if (lower == QLatin1String("true") || lower == QLatin1String("1")) {
                return QVariant(true);
            }
            if (lower == QLatin1String("false") || lower == QLatin1String("0")) {
                return QVariant(false);
            }
            return QVariant(text);
        }
        case SettingType::Int: {
            bool parsed = false;
            const int number = text.toInt(&parsed);
            return parsed ? QVariant(number) : QVariant(text);
        }
        case SettingType::Double: {
            bool parsed = false;
            const double number = text.toDouble(&parsed);
            return parsed ? QVariant(number) : QVariant(text);
        }
        case SettingType::String:
        case SettingType::Enum:
            return QVariant(text);
    }
    return QVariant(text);
}

}  // namespace

SettingsStore::SettingsStore(tide::storage::StorageEngine& engine, QObject* parent)
    : QObject(parent), engine_(engine) {
    // Defaults first: a value() before load() returns the schema default, never an invalid
    // QVariant, so a view constructed early still renders.
    for (const SettingSpec& spec : SettingsSchema::specs()) {
        values_.insert(spec.key, spec.defaultValue);
    }
}

bool SettingsStore::load() {
    // One indexed read of one small table. Nothing is cached across commands (02 §4.2), so the
    // rows are read on the storage thread and interpreted here.
    QFuture<LoadResult> future = engine_.submit(
            tide::storage::StoragePriority::Interactive,
            [](tide::storage::StorageContext& context) -> LoadResult {
                LoadResult result;
                storage::SettingRepository repository(context.db);
                if (auto failure = repository.loadAll(&result.rows)) {
                    result.rows.clear();
                    result.error = failure->message;
                }
                return result;
            });
    future.waitForFinished();
    if (future.isCanceled()) {
        QMutexLocker locker(&mutex_);
        lastError_ = QStringLiteral("settings load was canceled: the storage engine is closing");
        return false;
    }

    const LoadResult result = future.result();
    if (!result.error.isEmpty()) {
        QMutexLocker locker(&mutex_);
        lastError_ = result.error;
        return false;
    }

    QHash<QString, QVariant> loaded;
    QStringList problems;
    for (const SettingSpec& spec : SettingsSchema::specs()) {
        loaded.insert(spec.key, spec.defaultValue);
        if (!result.rows.contains(spec.key)) {
            continue;
        }
        const SettingValidation validation =
                SettingsSchema::validate(spec.key, decodeValue(spec, result.rows.value(spec.key)));
        if (validation.ok) {
            loaded.insert(spec.key, validation.value);
        } else {
            problems.append(validation.error);
        }
    }

    {
        QMutexLocker locker(&mutex_);
        values_ = loaded;
        lastError_ = problems.join(QStringLiteral("; "));
    }
    return true;
}

QVariant SettingsStore::value(const QString& key) const {
    QMutexLocker locker(&mutex_);
    return values_.value(key);
}

bool SettingsStore::contains(const QString& key) const {
    return SettingsSchema::contains(key);
}

QStringList SettingsStore::keys() const {
    QStringList result;
    result.reserve(SettingsSchema::specs().size());
    for (const SettingSpec& spec : SettingsSchema::specs()) {
        result.append(spec.key);
    }
    return result;
}

QString SettingsStore::lastError() const {
    QMutexLocker locker(&mutex_);
    return lastError_;
}

bool SettingsStore::set(const QString& key, const QVariant& value) {
    const SettingSpec* spec = SettingsSchema::find(key);
    if (spec == nullptr) {
        QMutexLocker locker(&mutex_);
        lastError_ = QStringLiteral("%1: unknown setting key").arg(key);
        return false;
    }

    const SettingValidation validation = SettingsSchema::validate(key, value);
    if (!validation.ok) {
        QMutexLocker locker(&mutex_);
        lastError_ = validation.error;
        return false;
    }

    QVariant previous;
    {
        QMutexLocker locker(&mutex_);
        previous = values_.value(key, spec->defaultValue);
    }

    const QString encoded = encodeValue(*spec, validation.value);
    QFuture<QString> future = engine_.submit(
            tide::storage::StoragePriority::Interactive,
            [key, encoded](tide::storage::StorageContext& context) -> QString {
                storage::SettingRepository repository(context.db);
                if (auto failure = repository.set(key, encoded)) {
                    return failure->message;
                }
                return QString();
            });

    // A rejected submit means the engine is closing: the write can never land, so the live value
    // must not change either.
    if (future.isCanceled()) {
        QMutexLocker locker(&mutex_);
        lastError_ = QStringLiteral("%1: the storage engine is not accepting writes").arg(key);
        return false;
    }

    {
        QMutexLocker locker(&mutex_);
        values_.insert(key, validation.value);
        lastError_.clear();
    }
    // Queued before the announcement: a slot that calls set() re-entrantly appends behind this
    // entry, and the reaper it triggers must never see a cache value whose write it cannot find.
    pending_.append(PendingWrite{key, previous, future});
    // Live first: phase 4/5 consumers react to the change immediately, and the write follows on
    // the storage thread.
    emit settingChanged(key, validation.value);
    reapFinishedWrites();
    return true;
}

void SettingsStore::waitForPendingWrites() {
    while (!pending_.isEmpty()) {
        pending_.first().future.waitForFinished();
        reapFinishedWrites();
    }
}

void SettingsStore::reapFinishedWrites() {
    // Notifications are collected and emitted after the pass: a slot may call set(), which
    // appends to (and reaps from) pending_. Emitting from inside the loop would let that shrink
    // the vector under the index below and read past the end.
    struct Reverted {
        QString key;
        QVariant previous;
        QString error;
    };
    QVector<Reverted> reverted;

    for (qsizetype index = pending_.size(); index > 0; --index) {
        PendingWrite& write = pending_[index - 1];
        if (!write.future.isFinished()) {
            continue;
        }
        const QString error = write.future.isCanceled() ? QString() : write.future.result();
        if (error.isEmpty()) {
            pending_.removeAt(index - 1);
            continue;
        }
        // The database refused the value, so the live one is not what is persisted. Restore
        // the previous value and say so; a silent divergence would resurface after restart.
        {
            QMutexLocker locker(&mutex_);
            values_.insert(write.key, write.previous);
            lastError_ = QStringLiteral("%1: %2").arg(write.key, error);
        }
        reverted.append(Reverted{write.key, write.previous, error});
        pending_.removeAt(index - 1);
    }

    for (const Reverted& entry : reverted) {
        emit persistenceFailed(entry.key, entry.error);
        emit settingChanged(entry.key, entry.previous);
    }
}

}  // namespace tide::services
