#include "storage/repositories/article_ai_repository.h"

#include <QHash>

#include "storage/repositories/statement.h"

namespace tide::storage {
namespace {

core::RuleScope scopeFrom(const QString& text) {
    if (text == QLatin1String("folder")) return core::RuleScope::Folder;
    if (text == QLatin1String("feed")) return core::RuleScope::Feed;
    return core::RuleScope::All;
}

std::optional<StorageError> loadAncestors(Database& db, qint64 feedId, QSet<qint64>* out) {
    Statement statement(db,
                        "WITH RECURSIVE up(id, depth) AS ("
                        "  SELECT folder_id, 0 FROM feed WHERE id = ?1 AND folder_id IS NOT NULL"
                        "  UNION ALL"
                        "  SELECT f.parent_id, up.depth + 1 FROM folder f JOIN up ON f.id = up.id"
                        "  WHERE f.parent_id IS NOT NULL AND up.depth < ?2"
                        ") SELECT id FROM up",
                        "folder ancestors");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, feedId)) return failure;
    if (auto failure = statement.bind(2, core::kMaxFolderDepth)) return failure;
    bool row = false;
    while (true) {
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        out->insert(statement.integer64(0));
    }
}

}  // namespace

ArticleAiRepository::ArticleAiRepository(Database& db) : db_(db) {}

std::optional<StorageError> ArticleAiRepository::find(qint64 articleId, const QString& kind,
                                                      const QString& targetLang,
                                                      tide::ArticleAiResult* out, bool* found) {
    *found = false;
    Statement statement(db_,
                        "SELECT id, model, content, created_at FROM article_ai "
                        "WHERE article_id = ?1 AND kind = ?2 AND target_lang = ?3",
                        "article_ai find");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, articleId)) return failure;
    if (auto failure = statement.bind(2, kind)) return failure;
    // A null QString would bind NULL, which equals nothing.
    if (auto failure = statement.bind(3, targetLang.isNull() ? QStringLiteral("") : targetLang)) {
        return failure;
    }
    if (auto failure = statement.step(found)) return failure;
    if (*found) {
        out->id = statement.integer64(0);
        out->articleId = articleId;
        out->kind = kind;
        out->targetLang = targetLang;
        out->model = statement.text(1);
        out->content = statement.text(2);
        out->createdAt = statement.integer64(3);
    }
    return std::nullopt;
}

std::optional<StorageError> ArticleAiRepository::upsert(const tide::ArticleAiResult& result) {
    Statement statement(db_,
                        "INSERT INTO article_ai (article_id, kind, target_lang, model, content, "
                        "created_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6) "
                        "ON CONFLICT(article_id, kind, target_lang) DO UPDATE SET "
                        "model = excluded.model, content = excluded.content, "
                        "created_at = excluded.created_at",
                        "article_ai upsert");
    if (auto failure = statement.failure()) return failure;
    // A null QString would bind NULL into NOT NULL columns.
    const auto text = [](const QString& value) {
        return value.isNull() ? QStringLiteral("") : value;
    };
    if (auto failure = statement.bind(1, result.articleId)) return failure;
    if (auto failure = statement.bind(2, result.kind)) return failure;
    if (auto failure = statement.bind(3, text(result.targetLang))) return failure;
    if (auto failure = statement.bind(4, text(result.model))) return failure;
    if (auto failure = statement.bind(5, text(result.content))) return failure;
    if (auto failure = statement.bind(6, result.createdAt)) return failure;
    bool row = false;
    return statement.step(&row);
}

std::optional<StorageError> ArticleAiRepository::source(qint64 articleId, AiArticleSource* out,
                                                        bool* found) {
    *found = false;
    Statement statement(db_, "SELECT title, content_text FROM article WHERE id = ?1",
                        "article_ai source");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, articleId)) return failure;
    if (auto failure = statement.step(found)) return failure;
    if (*found) {
        out->title = statement.text(0);
        out->text = statement.text(1);
    }
    return std::nullopt;
}

std::optional<StorageError> ArticleAiRepository::rulesUsing(const QString& operatorName,
                                                            QVector<core::RuleDefinition>* out) {
    Statement statement(db_,
                        "SELECT id, scope_type, COALESCE(scope_folder_id, scope_feed_id, 0), "
                        "match_json, action_json, stop, position FROM rule "
                        "WHERE enabled = 1 AND instr(match_json, ?1) > 0 ORDER BY position, id",
                        "rules by operator");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, operatorName)) return failure;
    bool row = false;
    while (true) {
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        core::RuleDefinition rule;
        rule.id = statement.integer64(0);
        rule.scope = scopeFrom(statement.text(1));
        rule.scopeId = statement.integer64(2);
        rule.matchJson = statement.text(3);
        rule.actionJson = statement.text(4);
        rule.stop = statement.boolean(5);
        rule.position = statement.integer(6);
        out->append(rule);
    }
}

std::optional<StorageError> ArticleAiRepository::articlesAfter(qint64 afterId, int limit,
                                                               QVector<AiRuleArticle>* out) {
    QHash<qint64, QSet<qint64>> ancestorsByFeed;
    Statement statement(db_,
                        "SELECT a.id, a.feed_id, f.url, a.guid, a.url, a.title, a.author, "
                        "a.summary, a.published_at, a.content_text, a.word_count, "
                        "EXISTS(SELECT 1 FROM enclosure e WHERE e.article_id = a.id) "
                        "FROM article a JOIN feed f ON f.id = a.feed_id "
                        "WHERE a.id > ?1 AND a.is_hidden = 0 ORDER BY a.id LIMIT ?2",
                        "articles after");
    if (auto failure = statement.failure()) return failure;
    if (auto failure = statement.bind(1, afterId)) return failure;
    if (auto failure = statement.bind(2, limit)) return failure;
    bool row = false;
    while (true) {
        if (auto failure = statement.step(&row)) return failure;
        if (!row) return std::nullopt;
        AiRuleArticle article;
        article.id = statement.integer64(0);
        article.feedId = statement.integer64(1);
        article.feedUrl = statement.text(2);
        article.item.guid = statement.text(3);
        article.item.url = QUrl(statement.text(4));
        article.item.title = statement.text(5);
        article.item.author = statement.text(6);
        article.item.summary = statement.text(7);
        article.item.publishedAt = statement.integer64(8);
        article.plainText = statement.text(9);
        article.wordCount = statement.integer(10);
        if (statement.boolean(11)) article.item.enclosures.append(tide::ParsedEnclosure{});
        auto known = ancestorsByFeed.find(article.feedId);
        if (known == ancestorsByFeed.end()) {
            QSet<qint64> ancestors;
            if (auto failure = loadAncestors(db_, article.feedId, &ancestors)) return failure;
            known = ancestorsByFeed.insert(article.feedId, ancestors);
        }
        article.ancestorFolderIds = known.value();
        out->append(article);
    }
}

std::optional<StorageError> ArticleAiRepository::newestArticleId(qint64* id) {
    Statement statement(db_, "SELECT COALESCE(MAX(id), 0) FROM article", "newest article id");
    if (auto failure = statement.failure()) return failure;
    bool row = false;
    if (auto failure = statement.step(&row)) return failure;
    *id = statement.integer64(0);
    return std::nullopt;
}

}  // namespace tide::storage
