#include "storage/storage_engine.h"

#include <utility>

#include "core/log.h"

namespace tide::storage {
namespace {

// postAfter() work: no promise, no result, so a delayed command carries only its callable.
class PostedCommand final : public StorageCommand {
public:
    PostedCommand(StoragePriority priority, std::function<void(StorageContext&)> fn)
        : priority_(priority), fn_(std::move(fn)) {}

    StoragePriority priority() const noexcept override { return priority_; }

    bool run(StorageContext& context) override {
        try {
            fn_(context);
        } catch (...) {
            // Isolation point: posted work is fire-and-forget, so the only consumer of a
            // failure is the log; losing the storage thread would lose the connection.
            core::Logger::get("db")->warn(
                "tide storage: a posted command failed and its work is lost");
            return false;
        }
        return true;
    }

private:
    StoragePriority priority_;
    std::function<void(StorageContext&)> fn_;
};

}  // namespace

StorageEngine::StorageEngine(QString dbPath) : dbPath_(std::move(dbPath)) {}

StorageEngine::~StorageEngine() {
    close();
}

std::optional<StorageError> StorageEngine::start() {
    if (started_) {
        return startupError_;
    }
    if (!thread_) {
        thread_ = std::make_unique<StorageThread>(dbPath_);
        for (auto& hook : pendingCancelHooks_) {
            thread_->addCancelHook(std::move(hook));
        }
        pendingCancelHooks_.clear();
    }
    started_ = true;
    thread_->start();
    startupError_ = thread_->waitUntilReady();
    return startupError_;
}

bool StorageEngine::postAfter(StoragePriority priority, std::chrono::milliseconds delay,
                              std::function<void(StorageContext&)> fn) {
    if (!thread_ || !fn) {
        return false;
    }
    return thread_->post(priority, delay, std::make_unique<PostedCommand>(priority, std::move(fn)));
}

void StorageEngine::addCancelHook(std::function<void()> hook) {
    if (!hook) {
        return;
    }
    if (!thread_) {
        pendingCancelHooks_.push_back(std::move(hook));
        return;
    }
    thread_->addCancelHook(std::move(hook));
}

void StorageEngine::close() {
    if (!thread_) {
        return;
    }
    thread_->shutdown();
}

StorageSignals* StorageEngine::storageSignals() {
    return thread_ ? thread_->signalsObject() : nullptr;
}

StorageStats StorageEngine::stats() const {
    return thread_ ? thread_->stats() : StorageStats{};
}

}  // namespace tide::storage
