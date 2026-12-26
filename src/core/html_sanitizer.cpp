#include "core/html_sanitizer.h"

#include "core/html_dom.h"
#include "core/html_walker.h"

namespace tide::core {
namespace {

constexpr qsizetype kMaxExcerptLength = 240;

QString makeExcerpt(const QString& plainText) {
    // Twice the limit is plenty: whitespace runs in plain text are at most two characters.
    QString text = plainText.left(2 * kMaxExcerptLength + 2).simplified();
    if (text.size() <= kMaxExcerptLength) {
        return text;
    }
    const qsizetype space = text.lastIndexOf(u' ', kMaxExcerptLength);
    qsizetype cut = space > 0 ? space : kMaxExcerptLength;
    if (space <= 0 && text.at(cut - 1).isHighSurrogate()) {
        --cut;
    }
    text.truncate(cut);
    return text;
}

}  // namespace

SanitizeResult HtmlSanitizer::sanitize(const QString& rawHtml, const QUrl& articleBaseUrl) {
    SanitizeResult result;
    if (rawHtml.isEmpty()) {
        return result;
    }
    const html::Document document(rawHtml, html::ParseMode::Fragment);
    lxb_dom_node_t* body = document.body();
    if (body == nullptr) {
        result.error = QStringLiteral("HTML could not be parsed");
        return result;
    }

    html::AllowlistWalker walker(articleBaseUrl);
    const bool complete = walker.walk(body);
    result.sanitizedHtml = walker.writer().takeHtml();
    result.plainText = walker.writer().takePlainText();
    result.excerpt = makeExcerpt(result.plainText);
    result.wordCount = html::countWords(result.plainText);
    result.imageUrls = walker.takeImageUrls();
    result.truncated = document.truncated() || !complete;
    return result;
}

}  // namespace tide::core
