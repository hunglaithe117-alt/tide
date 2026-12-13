#include "storage/storage_signals.h"

namespace tide::storage {

StorageSignals::StorageSignals(QObject* parent) : QObject(parent) {
    // Queued delivery of a QVector<qint64> argument needs the type in the meta-object system.
    // QList<qlonglong> is already declared; registering is idempotent and keeps the signal
    // usable from a receiver that connects before any emission.
    qRegisterMetaType<QVector<qint64>>();
}

}  // namespace tide::storage
