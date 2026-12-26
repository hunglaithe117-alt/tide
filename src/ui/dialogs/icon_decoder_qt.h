// Qt-backed favicon decoder (D-004): lives in tide_ui so tide_services never links Qt6::Gui.
#pragma once

#include <QByteArray>

#include "services/icon_decoder.h"

namespace tide::ui {

class IconDecoderQt final : public services::IIconDecoder {
public:
    IconDecoderQt() = default;
    ~IconDecoderQt() override = default;

    // Decodes raw icon bytes via QImageReader, downscales to at most
    // services::kFeedIconPixels (64x64) keeping aspect ratio, and encodes as PNG.
    // Returns empty QByteArray if bytes are empty, oversized, or corrupted.
    // Safe to call from worker pool threads (uses QImage only, never QPixmap).
    QByteArray toIconPng(const QByteArray& bytes) const override;
};

}  // namespace tide::ui
