#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>
#include <vector>

#include "platform/mac/speech_text.h"

using tide::platform::mac::mapSpeechRate;
using tide::platform::mac::SpeechChunk;
using tide::platform::mac::splitForSpeech;

namespace {

// Every chunk fits, is an exact substring in order, and nothing but whitespace is left out.
void requireFaithful(const QString& text, const std::vector<SpeechChunk>& chunks, int maxChars) {
    qsizetype position = 0;
    for (const SpeechChunk& chunk : chunks) {
        REQUIRE(chunk.text.size() <= maxChars);
        REQUIRE_FALSE(chunk.text.trimmed().isEmpty());
        REQUIRE(chunk.offset >= position);
        REQUIRE(text.mid(position, chunk.offset - position).trimmed().isEmpty());
        REQUIRE(text.mid(chunk.offset, chunk.text.size()) == chunk.text);
        position = chunk.offset + chunk.text.size();
    }
    REQUIRE(text.mid(position).trimmed().isEmpty());
}

}  // namespace

TEST_CASE("blank text yields no speech chunks", "[speech_text]") {
    REQUIRE(splitForSpeech(QString()).empty());
    REQUIRE(splitForSpeech(QStringLiteral(" \n\t\n ")).empty());
}

TEST_CASE("text at the limit stays in one chunk", "[speech_text]") {
    const QString text(2000, QLatin1Char('a'));
    REQUIRE(splitForSpeech(text).size() == 1);
    const auto chunks = splitForSpeech(text + QLatin1Char('a'));
    REQUIRE(chunks.size() == 2);
    REQUIRE(chunks[1].offset == 2000);
}

TEST_CASE("a long article splits at paragraph boundaries", "[speech_text]") {
    const QString paragraph = QStringLiteral("One sentence here. ").repeated(47).trimmed();
    QString text = QStringLiteral("\n\n");
    while (text.size() < 9000) text += paragraph + QStringLiteral("\n\n");

    const auto chunks = splitForSpeech(text);
    REQUIRE(chunks.size() >= 5);
    requireFaithful(text, chunks, 2000);
    for (const SpeechChunk& chunk : chunks) {
        REQUIRE(chunk.text.startsWith(QStringLiteral("One")));
        REQUIRE((chunk.text.size() + 2) % (paragraph.size() + 2) == 0);
    }
}

TEST_CASE("a paragraph over the limit splits at sentences, then words", "[speech_text]") {
    const QString sentences = QStringLiteral("Alpha beta gamma delta. ").repeated(20);
    auto chunks = splitForSpeech(sentences, 100);
    requireFaithful(sentences, chunks, 100);
    for (const SpeechChunk& chunk : chunks) REQUIRE(chunk.text.endsWith(QLatin1Char('.')));

    const QString words = QStringLiteral("alpha ").repeated(50);
    chunks = splitForSpeech(words, 32);
    requireFaithful(words, chunks, 32);
    for (const SpeechChunk& chunk : chunks) {
        REQUIRE(chunk.text.startsWith(QStringLiteral("alpha")));
        REQUIRE(chunk.text.endsWith(QStringLiteral("alpha")));
    }
}

TEST_CASE("splitting never breaks a surrogate pair or loses unpaired ones", "[speech_text]") {
    const QString emoji = QString::fromUtf8("\xF0\x9F\x98\x80").repeated(50);
    for (int limit = 0; limit <= 9; ++limit) {
        const auto chunks = splitForSpeech(emoji, limit);
        requireFaithful(emoji, chunks, std::max(limit, 2));
        for (const SpeechChunk& chunk : chunks) REQUIRE(chunk.text.isValidUtf16());
    }

    // One base letter with far more combining marks than fit in a chunk.
    const QString zalgo = QStringLiteral("a") + QString(500, QChar(0x0301));
    requireFaithful(zalgo, splitForSpeech(zalgo, 100), 100);

    const QString broken(300, QChar(0xD83D));
    requireFaithful(broken, splitForSpeech(broken, 7), 7);
}

TEST_CASE("speech rate stays in range and rises with the multiplier", "[speech_text]") {
    REQUIRE(mapSpeechRate(1.0F, 0.0F, 0.5F, 1.0F) == Catch::Approx(0.5F));

    float previous = -1.0F;
    for (const float multiplier : {0.75F, 1.0F, 1.25F, 1.5F, 1.75F, 2.0F, 2.25F, 2.5F}) {
        const float rate = mapSpeechRate(multiplier, 0.0F, 0.5F, 1.0F);
        REQUIRE(rate > previous);
        REQUIRE(rate < 1.0F);
        previous = rate;
    }

    REQUIRE(mapSpeechRate(0.5F, 0.0F, 0.5F, 1.0F) == 0.0F);
    REQUIRE(mapSpeechRate(4.0F, 0.0F, 0.5F, 1.0F) == 1.0F);
    REQUIRE(mapSpeechRate(1000.0F, 0.1F, 0.3F, 0.6F) == Catch::Approx(0.6F));
    REQUIRE(mapSpeechRate(0.01F, 0.1F, 0.3F, 0.6F) == Catch::Approx(0.1F));

    for (const float bad : {0.0F, -1.0F, std::numeric_limits<float>::infinity(), std::nanf("")}) {
        REQUIRE(mapSpeechRate(bad, 0.0F, 0.5F, 1.0F) == 0.5F);
    }
}
