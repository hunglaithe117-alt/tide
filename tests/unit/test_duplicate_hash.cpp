// articleDuplicateHash rules from 02 §2.2. Each expectation is a statement about feed
// identity ("these two posts are the same post"), not a re-run of the hash input.
#include <catch2/catch_test_macros.hpp>

#include <QChar>
#include <QString>

#include "core/hash.h"

using tide::core::articleDuplicateHash;

namespace {

bool isLowercaseHex(QStringView text) {
    for (const QChar character : text) {
        const bool digit = character >= QLatin1Char('0') && character <= QLatin1Char('9');
        const bool letter = character >= QLatin1Char('a') && character <= QLatin1Char('f');
        if (!digit && !letter) return false;
    }
    return true;
}

}  // namespace

TEST_CASE("test_article_duplicate_hash_returns_64_lowercase_hex", "[duplicate_hash]") {
    const QString digest = articleDuplicateHash(QStringLiteral("Hello,  World!"),
                                               QStringLiteral("<p>Body text…</p>"));
    REQUIRE(digest.size() == 64);
    REQUIRE(isLowercaseHex(digest));
}

TEST_CASE("test_article_duplicate_hash_ignores_title_case_whitespace_and_punctuation",
          "[duplicate_hash]") {
    const QString body = QStringLiteral("<p>Body text…</p>");
    REQUIRE(articleDuplicateHash(QStringLiteral("Hello,  World!"), body)
            == articleDuplicateHash(QStringLiteral("hello world"), body));
}

TEST_CASE("test_article_duplicate_hash_treats_vietnamese_normal_forms_equally",
          "[duplicate_hash]") {
    // U+1EBF / U+1EC7 written out, then the same words as base letters with combining marks:
    // one NFC string and one NFD string, distinct code point sequences, same post.
    const QString composed = QStringLiteral("Ti\u1EBFng Vi\u1EC7t h\u00F4m nay");
    const QString decomposed = QStringLiteral("Tie\u0302\u0301ng Vie\u0323\u0302t ho\u0302m nay");
    REQUIRE(composed != decomposed);

    const QString body = QStringLiteral("Cùng một bài viết.");
    REQUIRE(articleDuplicateHash(composed, body) == articleDuplicateHash(decomposed, body));
}

TEST_CASE("test_article_duplicate_hash_takes_the_body_prefix_after_nfkc", "[duplicate_hash]") {
    // 02 §2.2 step 2 normalises the body before its first 512 characters are taken: "ế" is one
    // code point composed and three decomposed, so a prefix cut first would drop the combining
    // marks of the decomposed spelling and hash one post two ways.
    const QString prefix(511, QLatin1Char('x'));
    const QString composed = prefix + QStringLiteral("\u1EBF");
    const QString decomposed = prefix + QStringLiteral("e\u0302\u0301");
    REQUIRE(composed.size() == 512);
    REQUIRE(decomposed.size() == 514);

    REQUIRE(articleDuplicateHash(QStringLiteral("Same title"), composed)
            == articleDuplicateHash(QStringLiteral("Same title"), decomposed));
}

TEST_CASE("test_article_duplicate_hash_ignores_body_beyond_512_characters", "[duplicate_hash]") {
    const QString title = QStringLiteral("Same title");
    const QString sharedPrefix(600, QLatin1Char('x'));
    REQUIRE(articleDuplicateHash(title, sharedPrefix + QStringLiteral("aaa"))
            == articleDuplicateHash(title, sharedPrefix + QStringLiteral("zzz")));

    // A difference inside the prefix still separates the two posts.
    const QString withinPrefix(511, QLatin1Char('x'));
    REQUIRE(articleDuplicateHash(title, withinPrefix + QStringLiteral("aaa"))
            != articleDuplicateHash(title, withinPrefix + QStringLiteral("zzz")));
}

TEST_CASE("test_article_duplicate_hash_separates_distinct_titles_and_bodies",
          "[duplicate_hash]") {
    const QString body = QStringLiteral("Body text");
    REQUIRE(articleDuplicateHash(QStringLiteral("Alpha"), body)
            != articleDuplicateHash(QStringLiteral("Beta"), body));
    REQUIRE(articleDuplicateHash(QStringLiteral("Alpha"), QStringLiteral("Body text"))
            != articleDuplicateHash(QStringLiteral("Alpha"), QStringLiteral("Different body")));
}

TEST_CASE("test_article_duplicate_hash_keeps_intra_token_punctuation", "[duplicate_hash]") {
    // Punctuation inside a token is semantic, so these are not the same post.
    const QString body = QStringLiteral("Body text");
    REQUIRE(articleDuplicateHash(QStringLiteral("C++"), body)
            != articleDuplicateHash(QStringLiteral("C"), body));
}

TEST_CASE("test_article_duplicate_hash_hashes_empty_inputs", "[duplicate_hash]") {
    const QString digest = articleDuplicateHash(QString(), QString());
    REQUIRE(digest.size() == 64);
    REQUIRE(isLowercaseHex(digest));
}

TEST_CASE("test_article_duplicate_hash_composes_the_title_before_folding_case",
          "[duplicate_hash]") {
    // 02 §2.2 step 1 — NFKC turns "\u2122" into "TM". Folding the case first leaves "TM" behind
    // for composition to produce, so "…™" and "…TM" hash apart; composition first, then the fold.
    const QString body = QStringLiteral("<p>Same body</p>");
    REQUIRE(QStringLiteral("\u2122").normalized(QString::NormalizationForm_KC)
            == QStringLiteral("TM"));
    REQUIRE(articleDuplicateHash(QStringLiteral("Apple Silicon\u2122"), body)
            == articleDuplicateHash(QStringLiteral("apple siliconTM"), body));
}
