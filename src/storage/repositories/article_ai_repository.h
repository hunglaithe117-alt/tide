// The `article_ai` table, and the article data the AI features read.
#pragma once

#include <QSet>
#include <QString>
#include <QVector>

#include <optional>

#include "core/rule_compiler.h"
#include "core/types.h"
#include "storage/database.h"

namespace tide::storage {

struct AiArticleSource {
    QString title;
    QString text;  // article.content_text: plain text, never markup.
};

// One stored article in the form a rule is evaluated against.
struct AiRuleArticle {
    qint64 id = 0;
    qint64 feedId = 0;
    QString feedUrl;
    tide::ParsedItem item;  // `html` stays empty.
    QString plainText;
    int wordCount = 0;
    QSet<qint64> ancestorFolderIds;
};

class ArticleAiRepository {
public:
    explicit ArticleAiRepository(Database& db);

    // `kind` is "summary" or "translation"; `targetLang` is empty for a summary.
    std::optional<StorageError> find(qint64 articleId, const QString& kind,
                                     const QString& targetLang, tide::ArticleAiResult* out,
                                     bool* found);

    // Replaces the row with the same article, kind and language.
    std::optional<StorageError> upsert(const tide::ArticleAiResult& result);

    std::optional<StorageError> source(qint64 articleId, AiArticleSource* out, bool* found);

    // Enabled rules whose match JSON mentions `operatorName`, in rule order.
    std::optional<StorageError> rulesUsing(const QString& operatorName,
                                           QVector<core::RuleDefinition>* out);

    // Articles stored after `afterId`, in id order. Hidden ones are left out.
    std::optional<StorageError> articlesAfter(qint64 afterId, int limit,
                                              QVector<AiRuleArticle>* out);

    // 0 for an empty table.
    std::optional<StorageError> newestArticleId(qint64* id);

private:
    Database& db_;
};

}  // namespace tide::storage
