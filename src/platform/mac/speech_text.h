// Text splitting and rate mapping for speech. Plain C++, no AVFoundation.
#pragma once

#include <QString>

#include <vector>

namespace tide::platform::mac {

struct SpeechChunk {
    int offset = 0;  // Position of `text` in the original string, in UTF-16 units.
    QString text;    // An exact substring of the original.
};

// Splits at the last paragraph break that fits, else at a sentence, word or character boundary.
// Whitespace between chunks is dropped, and blank text yields no chunks.
std::vector<SpeechChunk> splitForSpeech(const QString& plainText, int maxChars = 2000);

// Maps a UI speed multiplier to an AVSpeechUtterance rate, always inside [minRate, maxRate]. A
// multiplier that is not a positive finite number gives the default rate.
float mapSpeechRate(float multiplier, float minRate, float defaultRate, float maxRate);

}  // namespace tide::platform::mac
