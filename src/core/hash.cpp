#include "core/hash.h"

#include <QByteArray>
#include <QChar>
#include <QCryptographicHash>
#include <QLatin1Char>
#include <QString>
#include <QStringList>

namespace tide::core {
namespace {

// 02 §2.2 steps 1-2: runs of whitespace become one ASCII space, and the ends are trimmed.
QString collapseWhitespace(const QString& text) {
    QString collapsed;
    collapsed.reserve(text.size());
    bool separatorPending = false;
    for (const QChar character : text) {
        if (character.isSpace()) {
            separatorPending = !collapsed.isEmpty();
            continue;
        }
        if (separatorPending) {
            collapsed.append(QLatin1Char(' '));
            separatorPending = false;
        }
        collapsed.append(character);
    }
    return collapsed;
}

// Keeps at most `count` Unicode code points: a surrogate pair counts as one character, so a
// 512-character prefix cannot end in a dangling half of a pair.
QString firstCodePoints(const QString& text, int count) {
    qsizetype end = 0;
    int taken = 0;
    while (end < text.size() && taken < count) {
        const QChar character = text.at(end);
        const bool surrogatePair = character.isHighSurrogate() && end + 1 < text.size();
        end += surrogatePair ? 2 : 1;
        ++taken;
    }
    return text.left(end);
}

// Punctuation adjacent to a token boundary is cosmetic in syndicated titles ("Hello,  World!"
// and "hello world" are the same post), while punctuation inside a token can be semantic
// ("c++", "node.js"), so only the token edges are stripped.
QString stripTokenEdgePunctuation(const QString& text) {
    const QStringList tokens = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QStringList stripped;
    stripped.reserve(tokens.size());
    for (const QString& token : tokens) {
        qsizetype begin = 0;
        qsizetype end = token.size();
        while (begin < end && token.at(begin).isPunct()) ++begin;
        while (end > begin && token.at(end - 1).isPunct()) --end;
        if (end > begin) stripped.append(token.mid(begin, end - begin));
    }
    return stripped.join(QLatin1Char(' '));
}

}  // namespace

QString articleDuplicateHash(const QString& title, const QString& plainText) {
    // Step 1: NFKC, lowercase, collapse whitespace, strip edge punctuation. Composition runs
    // before the case fold for the same reason it runs before the body prefix is cut: NFKC maps
    // "™" to "TM", so folding first would leave "TM" and "tm" as two spellings of one title.
    const QString normalisedTitle = stripTokenEdgePunctuation(
        collapseWhitespace(title.normalized(QString::NormalizationForm_KC).toLower()));

    // Step 2: the same treatment for the first 512 characters of the body, minus the
    // punctuation rule — body punctuation carries meaning (code, numbers) and is kept.
    //
    // NFKC runs before the prefix is cut: composition shrinks "e" + two combining marks into one
    // code point, so a boundary that was applied first would leave a bare base letter or a
    // dangling mark and two spellings of one post would hash apart.
    const QString normalisedBody = collapseWhitespace(
        firstCodePoints(plainText.normalized(QString::NormalizationForm_KC).toLower(), 512));

    // Step 3.
    QByteArray payload = normalisedTitle.toUtf8();
    payload.append('\n');
    payload.append(normalisedBody.toUtf8());
    return QString::fromLatin1(
        QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
}

}  // namespace tide::core
