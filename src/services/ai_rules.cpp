#include "services/ai_rules.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtConcurrent>

#include <algorithm>
#include <utility>

#include "core/log.h"
#include "services/ai_service.h"
#include "services/settings_store.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

using storage::AiRuleArticle;
using storage::ArticleAiRepository;
using storage::StorageContext;
using storage::StoragePriority;

constexpr int kArticlesPerPage = 10;
constexpr qsizetype kDescriptionsPerRequest = 20;
constexpr int kMaxBadReplies = 3;
constexpr int kLimitRecheckMs = 60 * 60 * 1000;

QString aiOperator() { return QStringLiteral("ai_matches"); }
QString stateKey() { return QStringLiteral("ai.rules_state"); }

template <typename T>
std::optional<T> resultOf(QFuture<T>& future) {
    if (future.resultCount() > 0) return future.result();
    try {
        future.waitForFinished();
    } catch (const std::exception& error) {
        core::Logger::get("rules")->error("command failed: {}", error.what());
    }
    return std::nullopt;
}

bool logStorageError(const std::optional<storage::StorageError>& error) {
    if (error) core::Logger::get("rules")->error("storage: {}", error->message.toStdString());
    return error.has_value();
}

core::RuleOutcome evaluateOne(const AiRuleArticle& article,
                              const QVector<core::CompiledRule>& rules) {
    core::RuleEvaluationContext context;
    context.feedId = article.feedId;
    context.ancestorFolderIds = article.ancestorFolderIds;
    context.feedUrlHost = QUrl(article.feedUrl).host();
    return core::RuleEngine::evaluate(article.item,
                                      core::RuleArticleText{article.plainText, article.wordCount},
                                      context, rules);
}

// The descriptions whose answer decides what happens to `article`.
QStringList openQuestions(const AiRuleArticle& article, const QVector<AiRule>& rules) {
    QStringList questions;
    for (const AiRule& rule : rules) {
        int matching = 0;
        for (const core::CompiledRule& variant : rule.variants) {
            if (!evaluateOne(article, {variant}).matchedRuleIds.isEmpty()) ++matching;
        }
        if (matching == 0) continue;
        if (matching == rule.variants.size()) {
            if (rule.variants.first().stop) break;
            continue;
        }
        questions += rule.descriptions;
    }
    questions.removeDuplicates();
    return questions;
}

}  // namespace

// Up to kArticlesPerPage consecutive articles, from loading to stored actions.
struct AiRules::Page {
    int generation = 0;
    QVector<core::RuleDefinition> definitions;
    QVector<AiRuleArticle> articles;
    qint64 newestId = 0;

    QVector<AiRule> rules;
    QVector<qsizetype> asked;   // Indexes into `articles`.
    QStringList questions;      // Everything any of them needs answered.
    qsizetype answered = 0;     // How many of `questions` have been sent and answered.
    QVector<QSet<QString>> matches;  // Per article: the descriptions it matches.
};

AiRules::AiRules(storage::StorageEngine& engine, SettingsStore& settings, AiService& ai,
                 ApplyActions apply, QObject* parent)
    : AiRules(engine, settings, ai, std::move(apply), Options{}, parent) {}

AiRules::AiRules(storage::StorageEngine& engine, SettingsStore& settings, AiService& ai,
                 ApplyActions apply, Options options, QObject* parent)
    : QObject(parent),
      engine_(engine),
      settings_(settings),
      ai_(ai),
      apply_(std::move(apply)),
      options_(std::move(options)) {
    if (!options_.today) options_.today = [] { return QDate::currentDate(); };
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &AiRules::run);
    connect(&settings_, &SettingsStore::settingChanged, this,
            [this](const QString& key, const QVariant&) {
                if (key == QLatin1String("ai.enabled")) {
                    // What arrived while AI was off is not sent later without being asked for.
                    if (ai_.isEnabled()) skipToNewest();
                } else if (key == QLatin1String("ai.rules_daily_calls")) {
                    if (limitReached_) timer_.start(options_.startDelayMs);
                    emit statusChanged();
                }
            });
    loadState();
    if (!ai_.isEnabled()) return;
    if (cursor_) {
        timer_.start(options_.startDelayMs);  // Articles left over from the last run.
    } else {
        skipToNewest();
    }
}

AiRules::~AiRules() = default;

void AiRules::loadState() {
    const QJsonObject state =
        QJsonDocument::fromJson(settings_.value(stateKey()).toString().toUtf8()).object();
    if (state.contains(QStringLiteral("cursor"))) {
        cursor_ = state.value(QStringLiteral("cursor")).toInteger();
    }
    day_ = QDate::fromString(state.value(QStringLiteral("day")).toString(), Qt::ISODate);
    callsToday_ = std::max(0, state.value(QStringLiteral("calls")).toInt());
    rollDay();
}

void AiRules::saveState() {
    QJsonObject state{{QStringLiteral("day"), day_.toString(Qt::ISODate)},
                      {QStringLiteral("calls"), callsToday_}};
    if (cursor_) state.insert(QStringLiteral("cursor"), *cursor_);
    const QString text = QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact));
    if (settings_.value(stateKey()).toString() != text) settings_.set(stateKey(), text);
}

void AiRules::rollDay() {
    const QDate today = options_.today();
    if (day_ == today) return;
    day_ = today;
    callsToday_ = 0;
    limitReached_ = false;
}

AiRulesStatus AiRules::status() const {
    AiRulesStatus status;
    const bool sameDay = day_ == options_.today();
    status.callsToday = sameDay ? callsToday_ : 0;
    status.dailyLimit = settings_.value(QStringLiteral("ai.rules_daily_calls")).toInt();
    status.limitReached = sameDay && limitReached_;
    status.lastError = lastError_;
    return status;
}

void AiRules::skipToNewest() {
    const int generation = ++generation_;
    running_ = true;
    engine_
        .submit(StoragePriority::Background,
                [](StorageContext& context) {
                    qint64 id = -1;
                    if (logStorageError(ArticleAiRepository(context.db).newestArticleId(&id))) {
                        return qint64{-1};
                    }
                    return id;
                })
        .then(this, [this, generation](QFuture<qint64> future) {
            if (generation != generation_) return;
            running_ = false;
            const qint64 id = resultOf(future).value_or(-1);
            if (id < 0) return;
            cursor_ = id;
            saveState();
            if (runAgain_) timer_.start(options_.startDelayMs);
            runAgain_ = false;
        });
}

void AiRules::articlesCommitted(const PostIngestEvent& event) {
    if (event.insertedIds.isEmpty() || !ai_.isEnabled()) return;
    // The database reuses the highest ids once their articles are deleted, as when a feed is
    // removed. The cursor moves only after this call for anything newly stored, so an id at or
    // below it is a reused one.
    const qint64 lowest = *std::min_element(event.insertedIds.begin(), event.insertedIds.end());
    if (cursor_ && lowest <= *cursor_) {
        cursor_ = lowest - 1;
        saveState();
        ++generation_;  // A run in progress would move the cursor past them again.
        running_ = false;
    }
    if (running_) {
        runAgain_ = true;
    } else if (!timer_.isActive() || timer_.remainingTime() > options_.startDelayMs) {
        timer_.start(options_.startDelayMs);
    }
}

void AiRules::run() {
    if (running_ || !ai_.isEnabled() || !cursor_) return;
    running_ = true;
    runAgain_ = false;
    rollDay();
    auto page = std::make_shared<Page>();
    page->generation = ++generation_;
    engine_
        .submit(StoragePriority::Background,
                [cursor = *cursor_](StorageContext& context) -> std::optional<Page> {
                    ArticleAiRepository repository(context.db);
                    Page page;
                    if (logStorageError(repository.rulesUsing(aiOperator(), &page.definitions))
                        || logStorageError(repository.newestArticleId(&page.newestId))) {
                        return std::nullopt;
                    }
                    if (!page.definitions.isEmpty()
                        && logStorageError(repository.articlesAfter(cursor, kArticlesPerPage,
                                                                    &page.articles))) {
                        return std::nullopt;
                    }
                    return page;
                })
        .then(this, [this, page](QFuture<std::optional<Page>> future) {
            if (page->generation != generation_) return;
            std::optional<Page> loaded = resultOf(future).value_or(std::nullopt);
            if (!loaded) {
                stopRun(options_.retryDelayMs);
                return;
            }
            const int generation = page->generation;
            *page = std::move(*loaded);
            page->generation = generation;
            onPage(page);
        });
}

// `retryDelayMs` < 0 waits for the next new article.
void AiRules::stopRun(int retryDelayMs) {
    running_ = false;
    if (runAgain_ && retryDelayMs < 0) retryDelayMs = options_.startDelayMs;
    runAgain_ = false;
    if (retryDelayMs >= 0) timer_.start(retryDelayMs);
    emit statusChanged();
}

void AiRules::onPage(const std::shared_ptr<Page>& page) {
    if (page->articles.isEmpty()) {
        cursor_ = page->newestId;
        saveState();
        stopRun(-1);
        return;
    }
    QtConcurrent::run([page] {
        for (const core::RuleDefinition& definition : std::as_const(page->definitions)) {
            // The text search also finds rules that only mention the operator in a value.
            if (!usesAiMatch(definition.matchJson)) continue;
            AiRuleCompileResult compiled = compileAiRule(definition);
            if (compiled.rule) {
                page->rules.append(std::move(*compiled.rule));
            } else {
                core::Logger::get("rules")->warn("AI rule {} is not valid: {}", definition.id,
                                                 compiled.error.toString().toStdString());
            }
        }
        page->matches.resize(page->articles.size());
        for (qsizetype i = 0; i < page->articles.size(); ++i) {
            const QStringList questions = openQuestions(page->articles.at(i), page->rules);
            if (questions.isEmpty()) continue;
            page->asked.append(i);
            page->questions += questions;
        }
        page->questions.removeDuplicates();
    }).then(this, [this, page] {
        if (page->generation == generation_) onPlanned(page);
    });
}

void AiRules::onPlanned(const std::shared_ptr<Page>& page) {
    const int limit = settings_.value(QStringLiteral("ai.rules_daily_calls")).toInt();
    const qsizetype needed =
        (page->questions.size() + kDescriptionsPerRequest - 1) / kDescriptionsPerRequest;
    // Checked for the whole page: a half-answered page would waste the calls it did make.
    limitReached_ = needed > 0 && limit > 0 && callsToday_ + needed > limit;
    if (limitReached_) {
        core::Logger::get("rules")->info("daily AI call limit reached");
        saveState();
        stopRun(kLimitRecheckMs);
        return;
    }
    askNext(page);
}

void AiRules::askNext(const std::shared_ptr<Page>& page) {
    if (page->answered >= page->questions.size()) {
        decide(page);
        return;
    }
    const QStringList questions = page->questions.mid(page->answered, kDescriptionsPerRequest);
    QVector<AiRuleText> texts;
    for (const qsizetype index : std::as_const(page->asked)) {
        texts.append({page->articles.at(index).item.title, page->articles.at(index).plainText});
    }
    // Counted before sending, so a crash cannot make calls free.
    ++callsToday_;
    saveState();
    ai_.complete(rulePrompt(questions, texts), net::FetchLane::Background)
        .then(this, [this, page, questions](const AiResult& reply) {
            if (page->generation != generation_) return;
            if (reply.status == AiStatus::Disabled || !ai_.isEnabled()) {
                stopRun(-1);
                return;
            }
            const auto verdicts =
                reply.ok() ? parseRuleReply(reply.content, page->asked.size(), questions.size())
                           : std::nullopt;
            if (!verdicts) {
                lastError_ =
                    reply.ok() ? tr("The model did not answer in the expected form.") : reply.message;
                core::Logger::get("rules")->warn("AI rule request failed");
                const bool aboutThisPage = reply.ok() || reply.status == AiStatus::BadResponse;
                if (aboutThisPage && ++badReplies_ >= kMaxBadReplies) {
                    // One page the model cannot handle must not hold up all later articles.
                    advance(page->articles.last().id);
                    return;
                }
                stopRun(options_.retryDelayMs);
                return;
            }
            lastError_.clear();
            for (qsizetype row = 0; row < verdicts->size(); ++row) {
                for (qsizetype i = 0; i < questions.size(); ++i) {
                    if (verdicts->at(row).at(i)) {
                        page->matches[page->asked.at(row)].insert(questions.at(i));
                    }
                }
            }
            page->answered += questions.size();
            askNext(page);
        });
}

void AiRules::decide(const std::shared_ptr<Page>& page) {
    QtConcurrent::run([page] {
        QVector<AiRuleHit> hits;
        for (qsizetype i = 0; i < page->articles.size(); ++i) {
            QVector<core::CompiledRule> chosen;
            for (const AiRule& rule : std::as_const(page->rules)) {
                qsizetype mask = 0;
                for (qsizetype bit = 0; bit < rule.descriptions.size(); ++bit) {
                    if (page->matches.at(i).contains(rule.descriptions.at(bit))) {
                        mask |= qsizetype{1} << bit;
                    }
                }
                chosen.append(rule.variants.at(mask));
            }
            AiRuleHit hit{page->articles.at(i).id, evaluateOne(page->articles.at(i), chosen)};
            if (!hit.outcome.matchedRuleIds.isEmpty()) hits.append(std::move(hit));
        }
        return hits;
    }).then(this, [this, page](const QVector<AiRuleHit>& hits) {
        if (page->generation != generation_) return;
        const qint64 last = page->articles.last().id;
        if (hits.isEmpty() || !apply_) {
            advance(last);
            return;
        }
        apply_(hits).then(this, [this, page, last](QFuture<bool> future) {
            if (page->generation != generation_) return;
            if (resultOf(future).value_or(false)) {
                advance(last);
            } else {
                stopRun(options_.retryDelayMs);
            }
        });
    });
}

void AiRules::advance(qint64 cursor) {
    cursor_ = cursor;
    badReplies_ = 0;
    saveState();
    stopRun(0);  // The next page; an empty one ends the run.
}

}  // namespace tide::services
