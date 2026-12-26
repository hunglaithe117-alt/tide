#include "ui/dialogs/icon_decoder_qt.h"

#include <QBuffer>
#include <QImage>
#include <QImageReader>
#include <QSize>

namespace tide::ui {
namespace {

constexpr qsizetype kMaxRawIconBytes = 4 * 1024 * 1024;
constexpr int kMaxSourceDimension = 4096;

}  // namespace

QByteArray IconDecoderQt::toIconPng(const QByteArray& bytes) const {
    if (bytes.isEmpty() || bytes.size() > kMaxRawIconBytes) return {};

    QByteArray copy = bytes;
    QBuffer input(&copy);
    if (!input.open(QIODevice::ReadOnly)) return {};

    QImageReader reader(&input);
    reader.setAutoTransform(true);
    if (!reader.canRead()) return {};

    const QSize declaredSize = reader.size();
    if (declaredSize.isValid()
        && (declaredSize.width() <= 0 || declaredSize.height() <= 0
            || declaredSize.width() > kMaxSourceDimension
            || declaredSize.height() > kMaxSourceDimension)) {
        return {};
    }

    QImage image = reader.read();
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) return {};
    if (image.width() > kMaxSourceDimension || image.height() > kMaxSourceDimension) return {};

    const int maxPx = services::kFeedIconPixels;
    if (image.width() > maxPx || image.height() > maxPx) {
        image = image.scaled(maxPx, maxPx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }

    if (image.format() != QImage::Format_ARGB32 && image.format() != QImage::Format_RGBA8888) {
        image = image.convertToFormat(QImage::Format_ARGB32);
    }

    QByteArray pngBytes;
    QBuffer output(&pngBytes);
    if (!output.open(QIODevice::WriteOnly)) return {};
    if (!image.save(&output, "PNG")) return {};
    return pngBytes;
}

}  // namespace tide::ui
