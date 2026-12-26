// Cross-Qt-version helper for creating a ready QFuture with a value without deprecation warnings
// (Qt 6.4/6.5 provide QtFuture::makeReadyFuture; Qt 6.6+ provides makeReadyValueFuture and
// deprecates makeReadyFuture in Qt 6.10).
#pragma once

#include <QFuture>
#include <QtGlobal>

#include <utility>

namespace tide::core {

template <typename T>
auto makeReadyFuture(T&& value) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    return QtFuture::makeReadyValueFuture(std::forward<T>(value));
#else
    return QtFuture::makeReadyFuture(std::forward<T>(value));
#endif
}

}  // namespace tide::core
