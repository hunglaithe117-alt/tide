#include "services/mcp_server.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QEventLoop>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPromise>
#include <QTextStream>

#include <algorithm>
#include <cstdio>

#include "core/search_query.h"
#include "services/briefing_service.h"
#include "services/settings_store.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/saved_search_repository.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

QJsonObject errorResponse(const QJsonValue& id, int code, const QString& message) {
    return QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), id},
        {QStringLiteral("error"),
         QJsonObject{{QStringLiteral("code"), code}, {QStringLiteral("message"), message}}},
    };
}

QJsonObject okResponse(const QJsonValue& id, const QJsonValue& result) {
    return QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), id},
        {QStringLiteral("result"), result},
    };
}

QJsonObject toolTextResult(const QJsonValue& id, const QJsonValue& payload, bool isError = false) {
    const QString text =
        payload.isString()
            ? payload.toString()
            : QString::fromUtf8(QJsonDocument(payload.isObject()
                                                  ? QJsonDocument(payload.toObject())
                                                  : QJsonDocument(payload.toArray()))
                                    .toJson(QJsonDocument::Compact));
    return okResponse(
        id, QJsonObject{{QStringLiteral("content"),
                         QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                                {QStringLiteral("text"), text}}}},
                        {QStringLiteral("isError"), isError}});
}

QFuture<QJsonObject> readyJson(QJsonObject obj) {
    QPromise<QJsonObject> p;
    p.start();
    p.addResult(std::move(obj));
    p.finish();
    return p.future();
}

QJsonArray toolDefinitions() {
    auto tool = [](const char* name, const char* desc, const QJsonObject& properties) {
        return QJsonObject{
            {QStringLiteral("name"), QLatin1String(name)},
            {QStringLiteral("description"), QLatin1String(desc)},
            {QStringLiteral("inputSchema"),
             QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                         {QStringLiteral("properties"), properties}}},
        };
    };
    return QJsonArray{
        tool("list_feeds", "List subscribed feeds with titles and unread counts.", {}),
        tool("list_articles", "List recent articles, optionally filtered by feed_id or unread_only.",
             QJsonObject{
                 {QStringLiteral("feed_id"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                 {QStringLiteral("unread_only"), QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
                 {QStringLiteral("limit"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
             }),
        tool("search_articles", "Full-text search across articles using Tide query syntax.",
             QJsonObject{
                 {QStringLiteral("query"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("limit"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
             }),
        tool("get_article", "Read the full plain text and metadata of one article by id.",
             QJsonObject{
                 {QStringLiteral("article_id"), QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
             }),
    };
}

}  // namespace

McpServer::McpServer(storage::StorageEngine& engine, const SettingsStore& settings)
    : engine_(engine), settings_(settings) {}

QFuture<QJsonObject> McpServer::handleRequest(const QJsonObject& request) {
    const bool hasId = request.contains(QLatin1String("id"));
    const QJsonValue id = request.value(QLatin1String("id"));
    const QString method = request.value(QLatin1String("method")).toString();

    if (!settings_.value(QStringLiteral("mcp.enabled")).toBool()) {
        if (!hasId) return readyJson(QJsonObject{});
        return readyJson(
            errorResponse(id, -32001, QStringLiteral("MCP access is disabled in Tide settings.")));
    }

    if (method == QLatin1String("initialize")) {
        return readyJson(okResponse(
            id, QJsonObject{
                    {QStringLiteral("protocolVersion"), QStringLiteral("2024-11-05")},
                    {QStringLiteral("capabilities"),
                     QJsonObject{{QStringLiteral("tools"), QJsonObject{}}}},
                    {QStringLiteral("serverInfo"),
                     QJsonObject{{QStringLiteral("name"), QStringLiteral("tide")},
                                 {QStringLiteral("version"), QStringLiteral("0.1.0")}}},
                }));
    }
    if (method == QLatin1String("notifications/initialized")) {
        return readyJson(QJsonObject{});
    }
    if (method == QLatin1String("tools/list")) {
        return readyJson(okResponse(id, QJsonObject{{QStringLiteral("tools"), toolDefinitions()}}));
    }
    if (method == QLatin1String("tools/call")) {
        const QJsonObject params = request.value(QLatin1String("params")).toObject();
        return callTool(id, params.value(QLatin1String("name")).toString(),
                        params.value(QLatin1String("arguments")).toObject());
    }
    if (!hasId) return readyJson(QJsonObject{});
    return readyJson(errorResponse(id, -32601, QStringLiteral("Method not found: %1").arg(method)));
}

QFuture<QJsonObject> McpServer::callTool(const QJsonValue& id, const QString& name,
                                         const QJsonObject& arguments) {
    if (name == QLatin1String("list_feeds")) {
        return engine_.submit(storage::StoragePriority::Background,
                              [id](storage::StorageContext& ctx) {
                                  storage::FeedRepository repo(ctx.db);
                                  QVector<Feed> feeds;
                                  if (auto err = repo.list(&feeds)) {
                                      return toolTextResult(id, err->message, true);
                                  }
                                  QJsonArray arr;
                                  for (const Feed& f : feeds) {
                                      arr.append(QJsonObject{
                                          {QStringLiteral("id"), f.id},
                                          {QStringLiteral("title"), f.displayTitle()},
                                          {QStringLiteral("site_url"), f.siteUrl},
                                          {QStringLiteral("disabled"), f.disabled},
                                      });
                                  }
                                  return toolTextResult(id, arr);
                              });
    }

    if (name == QLatin1String("list_articles")) {
        const qint64 feedId = arguments.value(QLatin1String("feed_id")).toInteger(0);
        const bool unreadOnly = arguments.value(QLatin1String("unread_only")).toBool(false);
        const int limit = std::clamp(arguments.value(QLatin1String("limit")).toInt(25), 1, 100);
        return engine_.submit(
            storage::StoragePriority::Background,
            [id, feedId, unreadOnly, limit](storage::StorageContext& ctx) {
                Scope scope = feedId > 0 ? Scope::feed(feedId)
                                         : (unreadOnly ? Scope::unread() : Scope::all());
                storage::PageFilter filter;
                if (unreadOnly && feedId > 0) filter.unreadOnly = true;
                storage::ArticleRepository repo(ctx.db);
                ArticleQuery query;
                query.scope = scope;
                query.limit = limit;
                QVector<ArticleListItem> items;
                if (auto err = repo.page(query, filter, 0, &items)) {
                    return toolTextResult(id, err->message, true);
                }
                QJsonArray arr;
                for (const ArticleListItem& a : items) {
                    arr.append(QJsonObject{
                        {QStringLiteral("id"), a.id},
                        {QStringLiteral("feed_id"), a.feedId},
                        {QStringLiteral("feed"), a.feedTitle},
                        {QStringLiteral("title"), a.title},
                        {QStringLiteral("excerpt"), a.excerpt},
                        {QStringLiteral("published_at"), a.publishedAt},
                        {QStringLiteral("is_read"), a.isRead},
                        {QStringLiteral("is_starred"), a.isStarred},
                    });
                }
                return toolTextResult(id, arr);
            });
    }

    if (name == QLatin1String("search_articles")) {
        const QString queryStr = arguments.value(QLatin1String("query")).toString().trimmed();
        const int limit = std::clamp(arguments.value(QLatin1String("limit")).toInt(25), 1, 100);
        return engine_.submit(
            storage::StoragePriority::Background, [id, queryStr, limit](storage::StorageContext& ctx) {
                storage::DatabaseNameResolver resolver;
                resolver.load(ctx.db);
                core::SearchParseContext pctx;
                pctx.now = QDateTime::currentSecsSinceEpoch();
                pctx.resolver = &resolver;
                const core::SearchQuery parsed = core::parseSearchQuery(queryStr, pctx);
                storage::SavedSearchRepository ss(ctx.db);
                QVector<qint64> ids;
                if (auto err = ss.matchingArticles(parsed, std::nullopt, limit, &ids)) {
                    return toolTextResult(id, err->message, true);
                }
                storage::ArticleRepository repo(ctx.db);
                QJsonArray arr;
                for (const qint64 artId : ids) {
                    ArticleDetail detail;
                    bool found = false;
                    if (!repo.detail(artId, &detail, &found) && found) {
                        arr.append(QJsonObject{
                            {QStringLiteral("id"), detail.id},
                            {QStringLiteral("title"), detail.title},
                            {QStringLiteral("url"), detail.url},
                            {QStringLiteral("published_at"), detail.publishedAt},
                        });
                    }
                }
                return toolTextResult(id, arr);
            });
    }

    if (name == QLatin1String("get_article")) {
        const qint64 articleId = arguments.value(QLatin1String("article_id")).toInteger(0);
        return engine_.submit(storage::StoragePriority::Background,
                              [id, articleId](storage::StorageContext& ctx) {
                                  storage::ArticleRepository repo(ctx.db);
                                  ArticleDetail d;
                                  bool found = false;
                                  if (auto err = repo.detail(articleId, &d, &found)) {
                                      return toolTextResult(id, err->message, true);
                                  }
                                  if (!found) {
                                      return toolTextResult(id, QStringLiteral("Article not found"),
                                                            true);
                                  }
                                  return toolTextResult(
                                      id, QJsonObject{
                                              {QStringLiteral("id"), d.id},
                                              {QStringLiteral("feed_id"), d.feedId},
                                              {QStringLiteral("title"), d.title},
                                              {QStringLiteral("url"), d.url},
                                              {QStringLiteral("author"), d.author},
                                              {QStringLiteral("published_at"), d.publishedAt},
                                              {QStringLiteral("content_text"), d.contentText},
                                              {QStringLiteral("note"), d.note},
                                              {QStringLiteral("is_read"), d.isRead},
                                              {QStringLiteral("is_starred"), d.isStarred},
                                          });
                              });
    }

    return readyJson(errorResponse(id, -32602, QStringLiteral("Unknown tool: %1").arg(name)));
}

int McpServer::runStdio() {
    if (!settings_.value(QStringLiteral("mcp.enabled")).toBool()) {
        QTextStream(stderr) << "tide_app: MCP access is disabled (enable mcp.enabled in settings)\n";
        return 1;
    }
    QTextStream in(stdin);
    QTextStream out(stdout);
    while (!in.atEnd()) {
        const QString line = in.readLine().trimmed();
        if (line.isEmpty()) continue;
        const QJsonDocument doc = QJsonDocument::fromJson(line.toUtf8());
        if (!doc.isObject()) {
            const QJsonObject err = errorResponse(QJsonValue::Null, -32700, QStringLiteral("Parse error"));
            out << QString::fromUtf8(QJsonDocument(err).toJson(QJsonDocument::Compact)) << '\n';
            out.flush();
            continue;
        }
        QFuture<QJsonObject> fut = handleRequest(doc.object());
        QEventLoop loop;
        QFutureWatcher<QJsonObject> watcher;
        QObject::connect(&watcher, &QFutureWatcher<QJsonObject>::finished, &loop, &QEventLoop::quit);
        watcher.setFuture(fut);
        if (!fut.isFinished()) loop.exec();
        const QJsonObject resp = fut.result();
        if (!resp.isEmpty()) {
            out << QString::fromUtf8(QJsonDocument(resp).toJson(QJsonDocument::Compact)) << '\n';
            out.flush();
        }
    }
    return 0;
}

}  // namespace tide::services
