// Image decoding needs Qt Gui, which this layer must not link. The UI layer implements this.
#pragma once

#include <QByteArray>

namespace tide::services {

inline constexpr int kFeedIconPixels = 64;

class IIconDecoder {
public:
    virtual ~IIconDecoder() = default;

    // PNG of at most kFeedIconPixels square, or empty when `bytes` is not a usable image. Called
    // on a pool thread.
    virtual QByteArray toIconPng(const QByteArray& bytes) const = 0;
};

}  // namespace tide::services
