#include "core/rule_engine.h"

#include <QElapsedTimer>
#include <QUrl>

#include <algorithm>
#include <optional>
#include <tuple>
#include <vector>

namespace tide::core {
namespace {

enum class Verdict { Match, NoMatch, Failed };

Verdict verdictOf(bool matched) {
    return matched ? Verdict::Match : Verdict::NoMatch;
}

// "Example.com." and "example.com" name the same host.
QString normalizedHost(QString host) {
    if (host.endsWith(QLatin1Char('.'))) host.chop(1);
    return host.toLower();
}

// The article's fields in comparable form, built on first use because most rules read one or two.
class Subject {
public:
    Subject(const ParsedItem& item, const RuleArticleText& text,
            const RuleEvaluationContext& context)
        : item_(item), text_(text), context_(context) {}

    const QString& title() { return cached(title_, item_.title); }
    const QString& author() { return cached(author_, item_.author); }
    const QString& content() { return cached(content_, text_.plainText); }
    const QString& url() {
        if (!url_) url_ = item_.url.toString(QUrl::FullyEncoded);
        return *url_;
    }
    const QString& domain() {
        if (!domain_) {
            const QString own = item_.url.host();
            domain_ = normalizedHost(own.isEmpty() ? context_.feedUrlHost : own);
        }
        return *domain_;
    }
    bool hasEnclosure() const { return !item_.enclosures.isEmpty(); }
    qint64 wordCount() const { return text_.wordCount; }

private:
    static const QString& cached(std::optional<QString>& slot, const QString& source) {
        if (!slot) slot = source.normalized(QString::NormalizationForm_C);
        return *slot;
    }

    const ParsedItem& item_;
    const RuleArticleText& text_;
    const RuleEvaluationContext& context_;
    std::optional<QString> title_;
    std::optional<QString> author_;
    std::optional<QString> content_;
    std::optional<QString> url_;
    std::optional<QString> domain_;
};

Verdict matchRegex(const QRegularExpression& regex, const QString& text) {
    qsizetype length = std::min(text.size(), kRuleRegexSubjectLimit);
    // Half a surrogate pair is invalid UTF-16, which PCRE2 refuses to match at all.
    if (length < text.size() && text.at(length - 1).isHighSurrogate()) --length;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const QRegularExpressionMatch match = regex.matchView(QStringView(text).left(length));
#else
    const QRegularExpressionMatch match = regex.match(text.left(length));
#endif
    if (!match.isValid()) return Verdict::Failed;
    return verdictOf(match.hasMatch());
}

bool inDomain(const QString& host, const QString& domain) {
    const QString ascii = QString::fromLatin1(QUrl::toAce(normalizedHost(host)));
    return ascii == domain || ascii.endsWith(QLatin1Char('.') + domain);
}

Verdict matchText(const RuleCondition& condition, const QString& text) {
    const Qt::CaseSensitivity cs =
        condition.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    switch (condition.op) {
        case RuleOp::Contains:
            return verdictOf(text.contains(condition.text, cs));
        case RuleOp::NotContains:
            return verdictOf(!text.contains(condition.text, cs));
        case RuleOp::Equals:
            return verdictOf(text.compare(condition.text, cs) == 0);
        case RuleOp::StartsWith:
            return verdictOf(text.startsWith(condition.text, cs));
        case RuleOp::EndsWith:
            return verdictOf(text.endsWith(condition.text, cs));
        case RuleOp::Matches:
            return matchRegex(condition.regex, text);
        // The compiler refuses these on a plain text field.
        case RuleOp::InDomain:
        case RuleOp::Gt:
        case RuleOp::Lt:
            return Verdict::Failed;
    }
    return Verdict::Failed;
}

Verdict matchNumber(const RuleCondition& condition, qint64 value) {
    switch (condition.op) {
        case RuleOp::Equals:
            return verdictOf(value == condition.number);
        case RuleOp::Gt:
            return verdictOf(value > condition.number);
        case RuleOp::Lt:
            return verdictOf(value < condition.number);
        case RuleOp::Contains:
        case RuleOp::NotContains:
        case RuleOp::StartsWith:
        case RuleOp::EndsWith:
        case RuleOp::Matches:
        case RuleOp::InDomain:
            return Verdict::Failed;
    }
    return Verdict::Failed;
}

Verdict matchCondition(const RuleCondition& condition, Subject& subject) {
    switch (condition.field) {
        case RuleField::Title:
            return matchText(condition, subject.title());
        case RuleField::Content:
            return matchText(condition, subject.content());
        case RuleField::Author:
            return matchText(condition, subject.author());
        case RuleField::Url:
            // Not domain(): that one falls back to the feed's host.
            if (condition.op == RuleOp::InDomain) {
                return verdictOf(inDomain(QUrl(subject.url()).host(), condition.text));
            }
            return matchText(condition, subject.url());
        case RuleField::Domain:
            if (condition.op == RuleOp::InDomain) {
                return verdictOf(inDomain(subject.domain(), condition.text));
            }
            return matchText(condition, subject.domain());
        case RuleField::HasEnclosure:
            return verdictOf(subject.hasEnclosure() == condition.flag);
        case RuleField::WordCount:
            return matchNumber(condition, subject.wordCount());
    }
    return Verdict::Failed;
}

// A failure ends the whole rule. Passing it up as "no match" would let an enclosing "not" turn an
// aborted pattern into a match.
Verdict matchNode(const RuleNode& node, Subject& subject) {
    switch (node.kind) {
        case RuleNode::Kind::Condition:
            return matchCondition(node.condition, subject);
        case RuleNode::Kind::Not: {
            const Verdict inner = matchNode(node.children.front(), subject);
            return inner == Verdict::Failed ? inner : verdictOf(inner == Verdict::NoMatch);
        }
        case RuleNode::Kind::All:
            for (const RuleNode& child : node.children) {
                const Verdict verdict = matchNode(child, subject);
                if (verdict != Verdict::Match) return verdict;
            }
            return Verdict::Match;
        case RuleNode::Kind::Any:
            for (const RuleNode& child : node.children) {
                const Verdict verdict = matchNode(child, subject);
                if (verdict != Verdict::NoMatch) return verdict;
            }
            return Verdict::NoMatch;
    }
    return Verdict::Failed;
}

bool inScope(const CompiledRule& rule, const RuleEvaluationContext& context) {
    switch (rule.scope) {
        case RuleScope::All:
            return true;
        case RuleScope::Folder:
            return context.ancestorFolderIds.contains(rule.scopeId);
        case RuleScope::Feed:
            return rule.scopeId == context.feedId;
    }
    return false;
}

void apply(const CompiledRule& rule, RuleOutcome& outcome) {
    outcome.matchedRuleIds.append(rule.id);
    for (const RuleAction& action : rule.actions) {
        switch (action.kind) {
            case RuleAction::Kind::MarkRead:
                outcome.markRead = true;
                break;
            case RuleAction::Kind::Star:
                outcome.star = true;
                break;
            case RuleAction::Kind::AddTag:
                outcome.tagsToAdd.insert(action.arg);
                break;
            case RuleAction::Kind::Notify:
                outcome.notify = true;
                break;
            case RuleAction::Kind::Hide:
                outcome.hide = true;
                break;
            case RuleAction::Kind::EnqueueWebhook:
                // Two rules naming one target must not post the article twice.
                if (!outcome.webhookTargetKeys.contains(action.arg)) {
                    outcome.webhookTargetKeys.append(action.arg);
                }
                break;
            case RuleAction::Kind::Stop:
                break;  // Already folded into CompiledRule::stop.
        }
    }
}

}  // namespace

RuleOutcome RuleEngine::evaluate(const ParsedItem& item, const RuleArticleText& text,
                                 const RuleEvaluationContext& context,
                                 const QVector<CompiledRule>& rules,
                                 const SlowRuleCallback& onSlowRule) {
    std::vector<const CompiledRule*> ordered;
    ordered.reserve(static_cast<std::size_t>(rules.size()));
    for (const CompiledRule& rule : rules) {
        if (rule.enabled && inScope(rule, context)) ordered.push_back(&rule);
    }
    std::sort(ordered.begin(), ordered.end(), [](const CompiledRule* a, const CompiledRule* b) {
        return std::tie(a->position, a->id) < std::tie(b->position, b->id);
    });

    RuleOutcome outcome;
    Subject subject(item, text, context);
    for (const CompiledRule* rule : ordered) {
        QElapsedTimer timer;
        if (onSlowRule) timer.start();
        const bool matched = matchNode(rule->match, subject) == Verdict::Match;
        if (onSlowRule && timer.elapsed() > kSlowRuleMs) onSlowRule(rule->id, timer.elapsed());
        if (!matched) continue;
        apply(*rule, outcome);
        if (rule->stop) break;
    }
    return outcome;
}

}  // namespace tide::core
