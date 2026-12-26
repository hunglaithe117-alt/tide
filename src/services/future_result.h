// Reading a future whose command may have been canceled or may have thrown.
#pragma once

#include <QFuture>

#include <exception>
#include <optional>

#include "core/log.h"

namespace tide::services {

// The value of a finished future, or nullopt when there is none. Every continuation needs this:
// closing the storage engine cancels the commands still in its queue.
template <typename T>
std::optional<T> resultOf(QFuture<T>& future, const char* logger) {
    if (future.resultCount() > 0) return future.result();
    try {
        future.waitForFinished();  // Rethrows a stored exception.
    } catch (const std::exception& error) {
        core::Logger::get(logger)->error("command failed: {}", error.what());
    }
    return std::nullopt;
}

}  // namespace tide::services
