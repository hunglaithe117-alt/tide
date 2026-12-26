#include "services/rule_preview.h"

#include <QHash>
#include <QUrl>
#include <QtConcurrent>

#include <optional>
#include <utility>

#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/rule_queries.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

struct SampleArticle {
    RulePreviewArticle info;
    ParsedItem item;
    core::RuleArticleText text;
    core::RuleEvaluationContext context;
};

struct Sample {
    QVector<SampleArticle> articles;
    QString error;
};

Scope sampleScope(const core::CompiledRule& rule) {
    switch (rule.scope) {
    case core::RuleScope::Folder:
        return Scope::folder(rule.scopeId, true);
    case core::RuleScope::Feed:
        return Scope::feed(rule.scopeId);
    case core::RuleScope::All:
        break;
    }
    return Scope::all();
}

QHash<qint64, core::RuleEvaluationContext> feedContexts(const QVector<Feed>& feeds,
                                                        const QVector<Folder>& folders) {
    QHash<qint64, std::optional<qint64>> parents;
    for (const Folder& folder : folders) parents.insert(folder.id, folder.parentId);

    QHash<qint64, core::RuleEvaluationContext> contexts;
    for (const Feed& feed : feeds) {
        core::RuleEvaluationContext context;
        context.feedId = feed.id;
        context.feedUrlHost = QUrl(feed.url).host();
        // The set doubles as the guard against a cycle.
        for (auto folder = feed.folderId; folder && !context.ancestorFolderIds.contains(*folder);
             folder = parents.value(*folder)) {
            context.ancestorFolderIds.insert(*folder);
        }
        contexts.insert(feed.id, context);
    }
    return contexts;
}

SampleArticle toSample(const ArticleDetail& detail) {
    SampleArticle sample;
    sample.info.id = detail.id;
    sample.info.title = detail.title;
    sample.info.publishedAt = detail.publishedAt;

    sample.item.guid = detail.guid;
    sample.item.url = QUrl(detail.url);
    sample.item.title = detail.title;
    sample.item.author = detail.author;
    sample.item.summary = detail.summary;
    sample.item.publishedAt = detail.publishedAt;
    for (const Enclosure& enclosure : detail.enclosures) {
        sample.item.enclosures.append(
            {QUrl(enclosure.url), enclosure.mime, enclosure.byteLength, enclosure.title});
    }
    sample.text.plainText = detail.contentText;
    sample.text.wordCount = detail.wordCount;
    return sample;
}

Sample loadSample(storage::Database& db, const Scope& scope) {
    Sample sample;
    const auto failed = [&sample](const std::optional<storage::StorageError>& error) {
        if (error) sample.error = error->message;
        return error.has_value();
    };
    QVector<Feed> feeds;
    QVector<Folder> folders;
    QVector<qint64> ids;
    if (failed(storage::FeedRepository(db).list(&feeds))) return sample;
    if (failed(storage::FolderRepository(db).list(&folders))) return sample;
    if (failed(storage::newestArticleIds(db, scope, kRulePreviewArticles, &ids))) return sample;

    const auto contexts = feedContexts(feeds, folders);
    QHash<qint64, QString> feedTitles;
    for (const Feed& feed : feeds) feedTitles.insert(feed.id, feed.displayTitle());

    storage::ArticleRepository articles(db);
    for (const qint64 id : ids) {
        ArticleDetail detail;
        bool found = false;
        if (failed(articles.detail(id, &detail, &found))) return sample;
        if (!found) continue;
        SampleArticle article = toSample(detail);
        article.info.feedTitle = feedTitles.value(detail.feedId);
        article.context = contexts.value(detail.feedId);
        sample.articles.append(std::move(article));
    }
    return sample;
}

RulePreview evaluate(const Sample& sample, const QVector<core::CompiledRule>& rules) {
    RulePreview preview;
    preview.error = sample.error;
    for (const SampleArticle& article : sample.articles) {
        RulePreviewArticle result = article.info;
        result.outcome =
            core::RuleEngine::evaluate(article.item, article.text, article.context, rules);
        if (result.matched()) ++preview.matched;
        preview.articles.append(result);
    }
    return preview;
}

RulePreview failedPreview(const QString& message) {
    RulePreview preview;
    preview.error = message;
    return preview;
}

}  // namespace

RulePreviewer::RulePreviewer(storage::StorageEngine& engine, QObject* parent)
    : QObject(parent), engine_(engine) {
    pool_.setMaxThreadCount(1);
}

RulePreviewer::~RulePreviewer() {
    pool_.clear();
}

void RulePreviewer::request(const QVector<core::RuleDefinition>& definitions) {
    const int generation = ++generation_;
    QVector<core::CompiledRule> rules;
    for (const core::RuleDefinition& definition : definitions) {
        core::RuleCompileResult compiled = core::RuleCompiler::compile(definition);
        if (!compiled.ok()) {
            emit ready(failedPreview(compiled.error.message));
            return;
        }
        compiled.rule->enabled = true;
        rules.append(std::move(*compiled.rule));
    }
    if (rules.isEmpty()) {
        emit ready({});
        return;
    }

    const auto deliver = [this, generation](const RulePreview& preview) {
        if (generation == generation_) emit ready(preview);
    };
    engine_
        .submit(storage::StoragePriority::Interactive,
                [scope = sampleScope(rules.first())](storage::StorageContext& context) {
                    return loadSample(context.db, scope);
                })
        .then(this,
              [this, generation, rules, deliver](QFuture<Sample> loaded) {
                  if (generation != generation_) return;
                  if (loaded.resultCount() == 0) {
                      deliver(failedPreview(tr("The articles could not be read.")));
                      return;
                  }
                  QtConcurrent::run(&pool_, evaluate, loaded.result(), rules).then(this, deliver);
              });
}

}  // namespace tide::services
