// The signals the storage thread emits and the UI thread receives (02 §4.1, 05 §3.1).
//
// This object is created and owned by StorageThread inside run(), so its thread affinity is the
// storage thread: every emission happens there and Qt's AutoConnection marshals delivery into
// whatever thread the receiver lives on. Emitting from any other thread would be an affinity
// violation that TSan cannot detect (T1.4 correction 2), which is why the submit facade is a
// plain object and the signals live here.
#pragma once

#include <QObject>
#include <QVector>

#include <QtGlobal>

namespace tide::storage {

// Latency samples of the diagnostics ring buffer (02 §4.1). `commandCount` counts every command
// executed since start(), including the ones a shutdown drained; the percentiles are computed
// over the last kLatencySampleCapacity commands only.
struct StorageStats {
    qint64 commandCount = 0;
    qint64 sampleCount = 0;  // Samples in the ring, capped at kLatencySampleCapacity.
    qint64 p50Ms = 0;
    qint64 p95Ms = 0;
    qint64 maxMs = 0;
    int queueDepth = 0;  // Commands waiting, measured when stats() was called.
};

// Affinity: storage thread. Connect with a queued connection (or Qt::AutoConnection, which
// queues automatically for a receiver on another thread).
class StorageSignals : public QObject {
    Q_OBJECT

public:
    explicit StorageSignals(QObject* parent = nullptr);

signals:
    // At most one emission of each kind per submitted command, after its transaction commits.
    void articlesInserted(const QVector<qint64>& articleIds);
    void articlesChanged(const QVector<qint64>& articleIds);
    void articlesRemoved(const QVector<qint64>& articleIds);
    void feedsChanged();
};

}  // namespace tide::storage
