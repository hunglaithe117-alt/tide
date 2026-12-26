// Carries framework callbacks, which may arrive on any thread and at any time, to the thread that
// owns a bridge. A callback block keeps the gate alive through a shared_ptr, never the bridge:
// once the bridge closes the gate, late callbacks are dropped instead of touching freed memory.
#pragma once

#include <QMetaObject>
#include <QObject>
#include <QThread>

#include <mutex>
#include <utility>

namespace tide::platform::mac {

class CallbackGate {
public:
    explicit CallbackGate(QObject* target) : target_(target) {}

    CallbackGate(const CallbackGate&) = delete;
    CallbackGate& operator=(const CallbackGate&) = delete;

    // Call from the target's destructor, on the target's thread. Work already queued is dropped by
    // Qt together with the target.
    void close() {
        const std::lock_guard<std::mutex> lock(mutex_);
        target_ = nullptr;
    }

    // Always queued, even on the target's own thread, so `work` never runs inside a framework call.
    template <typename Work>
    void post(Work&& work) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (target_ == nullptr) return;
        QMetaObject::invokeMethod(target_, std::forward<Work>(work), Qt::QueuedConnection);
    }

    // Immediate on the target's thread, queued from any other.
    template <typename Work>
    void run(Work&& work) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (target_ == nullptr) return;
            if (target_->thread() != QThread::currentThread()) {
                QMetaObject::invokeMethod(target_, std::forward<Work>(work), Qt::QueuedConnection);
                return;
            }
        }
        // Unlocked, because `work` may destroy the target, which closes this gate. The target
        // cannot disappear in between: it is destroyed on this same thread.
        work();
    }

private:
    std::mutex mutex_;
    QObject* target_;
};

}  // namespace tide::platform::mac
