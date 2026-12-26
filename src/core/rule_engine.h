// Evaluates the user's rules against one newly parsed article.
//
// The engine only decides; the caller applies the outcome. It performs no I/O, and its result
// depends on nothing but its arguments, so it is safe to call from several threads with the same
// rules.
#pragma once

#include <QSet>
#include <QString>
#include <QVector>

#include <functional>

#include "core/rule_compiler.h"
#include "core/types.h"

namespace tide::core {

// `matches` sees at most this many UTF-16 units of a field. Plain text operators take linear time
// and see the whole field.
inline constexpr qsizetype kRuleRegexSubjectLimit = 32 * 1024;

inline constexpr qint64 kSlowRuleMs = 25;

// Built once per feed fetch, not per article.
struct RuleEvaluationContext {
    qint64 feedId = 0;
    QSet<qint64> ancestorFolderIds;  // The feed's folder and all of its parents.
    QString feedUrlHost;             // `domain` of an article that has no link of its own.
};

// The sanitizer's output for the article; ParsedItem itself only holds the raw HTML.
struct RuleArticleText {
    QString plainText;
    int wordCount = 0;
};

struct RuleOutcome {
    bool markRead = false;
    bool star = false;
    bool hide = false;
    bool notify = false;
    QSet<QString> tagsToAdd;
    QVector<QString> webhookTargetKeys;  // In rule order, each target once.
    QVector<qint64> matchedRuleIds;      // In evaluation order.
};

class RuleEngine {
public:
    RuleEngine() = delete;

    // Reports a rule that took longer than kSlowRuleMs. The report comes after the rule returns:
    // Qt offers no way to interrupt a running match. What bounds a match is the subject limit and
    // the backtracking limit compiled into PCRE2, and that one counts per starting position: a
    // hostile pattern can still hold its thread for many seconds.
    using SlowRuleCallback = std::function<void(qint64 ruleId, qint64 elapsedMs)>;

    // Runs the enabled rules whose scope covers the feed in (position, id) order, whatever order
    // `rules` is in, until one with `stop` matches.
    //
    // A rule whose pattern hits the backtracking limit does not match, even if the pattern is
    // inside a "not". Speed never affects the outcome.
    static RuleOutcome evaluate(const ParsedItem& item, const RuleArticleText& text,
                                const RuleEvaluationContext& context,
                                const QVector<CompiledRule>& rules,
                                const SlowRuleCallback& onSlowRule = {});
};

}  // namespace tide::core
