// Shows what a rule would do, by running it on the newest stored articles in its scope.
//
// The decision is made by core::RuleEngine, exactly as when a feed is fetched. Nothing is changed.
#pragma once

#include <QObject>
#include <QString>
#include <QThreadPool>
#include <QVector>

#include "core/rule_engine.h"
#include "core/types.h"

namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

inline constexpr int kRulePreviewArticles = 50;

struct RulePreviewArticle {
    qint64 id = 0;
    QString title;
    QString feedTitle;
    qint64 publishedAt = 0;
    core::RuleOutcome outcome;

    bool matched() const { return !outcome.matchedRuleIds.isEmpty(); }
};

struct RulePreview {
    QVector<RulePreviewArticle> articles;  // Every article tried, newest first.
    int matched = 0;
    QString error;  // Why there is no preview. Empty on success.
};

class RulePreviewer : public QObject {
    Q_OBJECT

public:
    // `engine` must outlive the object.
    explicit RulePreviewer(storage::StorageEngine& engine, QObject* parent = nullptr);
    ~RulePreviewer() override;

    // Tries the rules together, in position order, on the articles of the first rule's scope. They
    // run whether or not they are enabled. A newer request replaces an unfinished one.
    void request(const QVector<core::RuleDefinition>& rules);
    // Drops an unfinished request.
    void cancel() { ++generation_; }

signals:
    // Also emitted, with an error, for rules that do not compile.
    void ready(const tide::services::RulePreview& preview);

private:
    storage::StorageEngine& engine_;
    // One thread: a slow pattern delays the next preview, not the rest of the application.
    QThreadPool pool_;
    int generation_ = 0;
};

}  // namespace tide::services
