// What Tide sends to a language model and how it reads the answer. Pure functions.
//
// Article and page text is written by strangers and may contain instructions aimed at the model.
// Every prompt therefore puts such text between markers with a random name that the text cannot
// guess, and says that whatever is between them is data. The answer is untrusted as well: it is
// only parsed into indexes and selectors, or shown as escaped text.
#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace tide::services {

// A summary sees the beginning of a longer article.
inline constexpr qsizetype kAiSummaryMaxChars = 16'000;
// A translation is sent in chunks, up to a total.
inline constexpr qsizetype kAiTranslationChunkChars = 6'000;
inline constexpr qsizetype kAiTranslationMaxChars = 48'000;
// How much of each article a rule description is checked against.
inline constexpr qsizetype kAiRuleArticleChars = 1'500;
inline constexpr qsizetype kAiSelectorPageChars = 24'000;

struct AiPrompt {
    QString system;
    QString user;
};

// `language` is a language name in English; empty keeps the article's own language.
AiPrompt summaryPrompt(const QString& title, const QString& text, const QString& language);
AiPrompt translationPrompt(const QString& text, const QString& language);

struct AiRuleText {
    QString title;
    QString text;
};
AiPrompt rulePrompt(const QStringList& descriptions, const QVector<AiRuleText>& articles);
// result[article][description]. Nothing when the reply is not the requested JSON.
std::optional<QVector<QVector<bool>>> parseRuleReply(const QString& reply, qsizetype articleCount,
                                                     qsizetype descriptionCount);

// CSS selectors for the HTML page adapter. All but `item` are relative to the item.
struct SelectorSuggestion {
    QString item;
    QString title;
    QString link;
    QString summary;
    QString date;
};
// `previousProblem` tells the model why its last suggestion failed. Empty on the first try.
AiPrompt selectorPrompt(const QString& condensedHtml, const QString& previousProblem);
std::optional<SelectorSuggestion> parseSelectorReply(const QString& reply);

// Cuts at a paragraph, line, sentence or word end where possible. Joining the pieces gives `text`.
QStringList splitText(const QString& text, qsizetype maxChars);
// At most `maxChars`, never half a surrogate pair.
QString clipText(const QString& text, qsizetype maxChars);

// The page's element structure for selectorPrompt(): scripts, styles, comments and the attributes a
// selector does not need are gone. Not sanitized; never render it.
QString condenseHtml(const QString& html, qsizetype maxChars);

// Drops the reasoning block that some local models put before their answer.
QString cleanReply(const QString& reply);

// Renders a reply for display. The text is escaped first; only headings, bullets, bold and
// paragraphs are then recognised, so no link, image or other markup can come out of a reply.
QString aiTextToHtml(const QString& text);

}  // namespace tide::services
