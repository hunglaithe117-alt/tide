// Rules with a condition a language model decides, such as "about layoffs in tech".
//
// The condition is {"op": "ai_matches", "value": "<description>"} anywhere a rule's match JSON
// allows a condition. core::RuleCompiler does not know it, so ingest leaves such rules alone.
// After ingest this service puts each new article through them, a few articles per request, and
// hands the resulting actions to `ApplyActions`.
//
// The model is asked only when its answer can change the result: "title contains X and ai_matches Y"
// costs nothing for articles without X in the title. `stop` ends the AI rules for an article; the
// ordinary rules have already run by then.
#pragma once

#include <QDate>
#include <QFuture>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>

#include "core/rule_compiler.h"
#include "core/rule_engine.h"
#include "services/post_ingest_sink.h"
#include "storage/repositories/article_ai_repository.h"

namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

class AiService;
class SettingsStore;

// Compiling such a rule lives in core, so that the rule table can check it before storing it.
using core::AiRule;
using core::AiRuleCompileResult;
using core::compileAiRule;
using core::kMaxAiConditionsPerRule;
using core::kMaxAiDescriptionLength;
using core::usesAiMatch;

struct AiRuleHit {
    qint64 articleId = 0;
    core::RuleOutcome outcome;
};

struct AiRulesStatus {
    int callsToday = 0;
    int dailyLimit = 0;  // 0 = unlimited.
    bool limitReached = false;
    QString lastError;  // Empty after a successful request.
};

class AiRules : public QObject, public IPostIngestSink {
    Q_OBJECT

public:
    // Stores the actions of `hits`. Resolves to false when nothing was stored; the articles are
    // then evaluated again later.
    using ApplyActions = std::function<QFuture<bool>(QVector<AiRuleHit> hits)>;

    struct Options {
        int startDelayMs = 2'000;  // Lets several feeds of one refresh share requests.
        int retryDelayMs = 15 * 60 * 1000;
        std::function<QDate()> today;  // Tests set the date.
    };

    // All references must outlive the object.
    AiRules(storage::StorageEngine& engine, SettingsStore& settings, AiService& ai,
            ApplyActions apply, QObject* parent = nullptr);
    AiRules(storage::StorageEngine& engine, SettingsStore& settings, AiService& ai,
            ApplyActions apply, Options options, QObject* parent = nullptr);
    ~AiRules() override;

    void articlesCommitted(const PostIngestEvent& event) override;

    AiRulesStatus status() const;

signals:
    void statusChanged();

private:
    struct Page;

    void loadState();
    void saveState();
    void skipToNewest();
    void rollDay();
    void run();
    void stopRun(int retryDelayMs);
    void onPage(const std::shared_ptr<Page>& page);
    void onPlanned(const std::shared_ptr<Page>& page);
    void askNext(const std::shared_ptr<Page>& page);
    void decide(const std::shared_ptr<Page>& page);
    void advance(qint64 cursor);

    storage::StorageEngine& engine_;
    SettingsStore& settings_;
    AiService& ai_;
    ApplyActions apply_;
    Options options_;
    QTimer timer_;

    // Articles up to this id are done. Unset until the first look at the table.
    std::optional<qint64> cursor_;
    QDate day_;
    int callsToday_ = 0;
    bool limitReached_ = false;
    QString lastError_;

    bool running_ = false;
    bool runAgain_ = false;
    int badReplies_ = 0;  // In a row, for the same page.
    int generation_ = 0;  // Raised to abandon the run in progress.
};

}  // namespace tide::services
