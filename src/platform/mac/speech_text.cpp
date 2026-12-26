#include "platform/mac/speech_text.h"

#include <QTextBoundaryFinder>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace tide::platform::mac {
namespace {

// Text past the limit that the boundary finder sees, so a boundary near the limit is judged with
// its real neighbours.
constexpr qsizetype kLookahead = 64;

bool isParagraphBreak(QChar c) {
    return c == QLatin1Char('\n') || c == QLatin1Char('\r') ||
           c == QChar(QChar::ParagraphSeparator);
}

// Last boundary of `type` in (0, limit], or 0 when there is none.
qsizetype lastBoundary(const QString& window, QTextBoundaryFinder::BoundaryType type,
                       qsizetype limit) {
    QTextBoundaryFinder finder(type, window);
    finder.setPosition(limit);
    if (finder.isAtBoundary()) return limit;
    return std::max<qsizetype>(finder.toPreviousBoundary(), 0);
}

// Length of the next chunk of `text` from `start`; more than `limit` characters remain.
qsizetype chunkLength(const QString& text, qsizetype start, qsizetype limit) {
    for (qsizetype length = limit; length > 0; --length) {
        if (isParagraphBreak(text.at(start + length - 1))) return length;
    }

    const QString window = text.mid(start, limit + kLookahead);
    for (const auto type : {QTextBoundaryFinder::Sentence, QTextBoundaryFinder::Word,
                            QTextBoundaryFinder::Grapheme}) {
        const qsizetype length = lastBoundary(window, type, limit);
        if (length > 0) return length;
    }

    // One "character" longer than the limit. Cut it, but never inside a surrogate pair.
    const bool splitsPair =
        window.at(limit - 1).isHighSurrogate() && window.at(limit).isLowSurrogate();
    return splitsPair ? limit - 1 : limit;
}

struct RatePoint {
    float multiplier;
    float position;  // -1 = minimum rate, 0 = default rate, 1 = maximum rate.
};

// The rate scale is far from linear: the maximum is about 4x, not 2x, the default speed. Measured
// on macOS 15 from the length of rendered audio; two compact voices agreed within 2%.
constexpr std::array<RatePoint, 13> kRateCurve{{
    {0.56F, -1.0F},
    {0.67F, -0.8F},
    {0.72F, -0.6F},
    {0.83F, -0.4F},
    {0.91F, -0.2F},
    {1.0F, 0.0F},
    {1.29F, 0.1F},
    {1.59F, 0.2F},
    {1.83F, 0.3F},
    {2.11F, 0.4F},
    {2.80F, 0.6F},
    {3.50F, 0.8F},
    {4.0F, 1.0F},
}};

float curvePosition(float multiplier) {
    if (multiplier <= kRateCurve.front().multiplier) return kRateCurve.front().position;
    for (std::size_t i = 1; i < kRateCurve.size(); ++i) {
        const RatePoint& low = kRateCurve[i - 1];
        const RatePoint& high = kRateCurve[i];
        if (multiplier <= high.multiplier) {
            const float t = (multiplier - low.multiplier) / (high.multiplier - low.multiplier);
            return low.position + t * (high.position - low.position);
        }
    }
    return kRateCurve.back().position;
}

}  // namespace

std::vector<SpeechChunk> splitForSpeech(const QString& plainText, int maxChars) {
    const qsizetype limit = std::max(maxChars, 2);  // Room for one surrogate pair.
    std::vector<SpeechChunk> chunks;

    qsizetype start = 0;
    while (true) {
        while (start < plainText.size() && plainText.at(start).isSpace()) ++start;
        if (start >= plainText.size()) return chunks;

        const qsizetype remaining = plainText.size() - start;
        const qsizetype length =
            remaining <= limit ? remaining : chunkLength(plainText, start, limit);
        qsizetype end = start + length;
        const qsizetype next = end;
        while (end > start && plainText.at(end - 1).isSpace()) --end;

        chunks.push_back({static_cast<int>(start), plainText.mid(start, end - start)});
        start = next;
    }
}

float mapSpeechRate(float multiplier, float minRate, float defaultRate, float maxRate) {
    if (!std::isfinite(multiplier) || multiplier <= 0.0F) return defaultRate;
    const float position = curvePosition(multiplier);
    const float span = position < 0.0F ? defaultRate - minRate : maxRate - defaultRate;
    return std::clamp(defaultRate + position * span, minRate, maxRate);
}

}  // namespace tide::platform::mac
