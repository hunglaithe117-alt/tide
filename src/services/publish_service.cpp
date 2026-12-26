#include "services/publish_service.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPromise>
#include <QSaveFile>
#include <QTimeZone>
#include <QXmlStreamWriter>

#include <algorithm>
#include <utility>

#include "core/search_query.h"
#include "net/smtp_message.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/saved_search_repository.h"
#include "storage/repositories/tag_repository.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

bool hasTraversalSegment(const QString& rawPath) {
    const QString normalized = QString(rawPath).replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QStringList parts = normalized.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        if (part == QLatin1String("..")) return true;
    }
    return false;
}

bool validateOutputDir(const QString& rawPath, QString* error) {
    const QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty()) {
        if (error) *error = QStringLiteral("Output directory is empty");
        return false;
    }
    if (hasTraversalSegment(trimmed)) {
        if (error) *error = QStringLiteral("Output directory must not contain '..' path traversal");
        return false;
    }
    const QFileInfo fi(trimmed);
    if (!fi.isAbsolute()) {
        if (error) *error = QStringLiteral("Output directory must be an absolute path");
        return false;
    }
    // Strip trailing slashes so QFileInfo::isSymLink() checks the directory itself, not its target.
    QString stripped = trimmed;
    while (stripped.size() > 1
           && (stripped.endsWith(QLatin1Char('/')) || stripped.endsWith(QLatin1Char('\\')))) {
        stripped.chop(1);
    }
    const QFileInfo directory(stripped);
    if (directory.isSymLink()) {
        if (error) *error = QStringLiteral("Refusing to publish to a symlinked directory");
        return false;
    }
    if (directory.exists() && !directory.isDir()) {
        if (error) *error = QStringLiteral("Output directory is a file, not a folder");
        return false;
    }
    if (directory.exists() && !directory.isWritable()) {
        if (error) *error = QStringLiteral("Tide is not allowed to write to the output directory");
        return false;
    }
    return true;
}

bool writeConfinedAtomically(const QString& rootDir, const QString& fileName,
                             const QByteArray& bytes, QString* error) {
    if (fileName.contains(QLatin1Char('/')) || fileName.contains(QLatin1Char('\\'))
        || fileName.contains(QLatin1String(".."))) {
        if (error) *error = QStringLiteral("Invalid output filename");
        return false;
    }
    if (!validateOutputDir(rootDir, error)) return false;

    const QDir dir(rootDir);
    if (!dir.exists() && !QDir().mkpath(rootDir)) {
        if (error) *error = QStringLiteral("Could not create publish directory");
        return false;
    }
    if (!validateOutputDir(rootDir, error)) return false;

    const QString canonicalRoot = dir.canonicalPath();
    if (canonicalRoot.isEmpty()) {
        if (error) *error = QStringLiteral("Publish directory cannot be resolved");
        return false;
    }
    const QString targetPath = QDir(canonicalRoot).filePath(fileName);
    const QFileInfo fi(targetPath);
    if (fi.isSymLink()) {
        if (error) *error = QStringLiteral("Refusing to write through symlink");
        return false;
    }
    if (!targetPath.startsWith(canonicalRoot + QLatin1Char('/'))) {
        if (error) *error = QStringLiteral("Output path escapes configured publish directory");
        return false;
    }

    QSaveFile file(targetPath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        if (error) *error = file.errorString();
        return false;
    }
    return true;
}

QString isoDate(qint64 epoch) {
    if (epoch <= 0) return {};
    return QDateTime::fromSecsSinceEpoch(epoch, QTimeZone::utc()).toString(Qt::ISODate);
}

QString safeHttpUrl(const QString& raw) {
    const QUrl u(raw);
    if (u.isValid() && (u.scheme() == QLatin1String("http") || u.scheme() == QLatin1String("https"))) {
        return u.toString(QUrl::FullyEncoded);
    }
    return {};
}

// The articles `target` publishes, newest first. Returns the reason on failure.
QString selectArticles(storage::Database& db, const storage::PublishTarget& target, qint64 now,
                       QVector<qint64>* ids) {
    using Source = storage::PublishTarget::Source;
    const int limit = std::clamp(target.maxItems, 1, 2000);
    const auto has = [&target](const auto& list) {
        return std::any_of(list.cbegin(), list.cend(),
                           [&target](const auto& entry) { return entry.id == target.sourceId; });
    };

    if (target.source == Source::SavedSearch) {
        storage::SavedSearchRepository searches(db);
        storage::SavedSearch search;
        bool found = false;
        if (auto err = searches.get(target.sourceId, &search, &found)) return err->message;
        if (!found) return QStringLiteral("Saved search not found");
        storage::DatabaseNameResolver resolver;
        resolver.load(db);
        core::SearchParseContext context;
        context.now = now;
        context.resolver = &resolver;
        const core::SearchQuery query = core::parseSearchQuery(search.query, context);
        if (auto err = searches.matchingArticles(query, std::nullopt, limit, ids)) {
            return err->message;
        }
        return {};
    }

    Scope scope = Scope::all();
    // A deleted folder or tag must not silently replace the published files with an empty feed.
    if (target.source == Source::Folder) {
        QVector<Folder> folders;
        if (auto err = storage::FolderRepository(db).list(&folders)) return err->message;
        if (!has(folders)) return QStringLiteral("Folder not found");
        scope = Scope::folder(target.sourceId, true);
    } else if (target.source == Source::Tag) {
        QVector<Tag> tags;
        if (auto err = storage::TagRepository(db).list(&tags)) return err->message;
        if (!has(tags)) return QStringLiteral("Tag not found");
        scope = Scope::tag(target.sourceId);
    }

    storage::ArticleRepository articles(db);
    storage::PageFilter filter;
    std::optional<KeysetCursor> cursor;
    while (ids->size() < limit) {
        ArticleQuery query;
        query.scope = scope;
        query.cursor = cursor;
        query.limit = std::min(limit - static_cast<int>(ids->size()), storage::kMaxPageLimit);
        QVector<ArticleListItem> items;
        if (auto err = articles.page(query, filter, 0, &items)) return err->message;
        for (const ArticleListItem& item : items) ids->append(item.id);
        if (items.size() < query.limit) break;
        const ArticleListItem& last = items.constLast();
        cursor = KeysetCursor::forDate(last.publishedAt, last.id);
    }
    return {};
}

}  // namespace

QByteArray renderRss2Feed(const storage::PublishTarget& target,
                          const QVector<storage::ExportArticle>& items, qint64 buildEpoch) {
    QByteArray out;
    QXmlStreamWriter xml(&out);
    xml.setAutoFormatting(true);
    xml.writeStartDocument();
    xml.writeStartElement(QStringLiteral("rss"));
    xml.writeAttribute(QStringLiteral("version"), QStringLiteral("2.0"));
    xml.writeStartElement(QStringLiteral("channel"));
    xml.writeTextElement(QStringLiteral("title"),
                         target.name.isEmpty() ? QStringLiteral("Tide Feed") : target.name);
    // No channel <link>: Tide does not know where these files will be served from, and a made-up
    // address would send readers to a host that is not the user's.
    xml.writeTextElement(QStringLiteral("description"),
                         QStringLiteral("Published by Tide (%1)").arg(target.name));
    xml.writeTextElement(QStringLiteral("lastBuildDate"), net::rfc5322Date(buildEpoch));

    for (const storage::ExportArticle& item : items) {
        xml.writeStartElement(QStringLiteral("item"));
        xml.writeTextElement(QStringLiteral("title"), item.title);
        const QString link = safeHttpUrl(item.url);
        if (!link.isEmpty()) xml.writeTextElement(QStringLiteral("link"), link);
        xml.writeStartElement(QStringLiteral("guid"));
        xml.writeAttribute(QStringLiteral("isPermaLink"), QStringLiteral("false"));
        xml.writeCharacters(item.guid.isEmpty() ? QStringLiteral("tide:%1").arg(item.id)
                                                : item.guid);
        xml.writeEndElement();
        if (item.publishedAt > 0) {
            xml.writeTextElement(QStringLiteral("pubDate"), net::rfc5322Date(item.publishedAt));
        }
        if (!item.author.isEmpty()) {
            xml.writeTextElement(QStringLiteral("author"), item.author);
        }
        // Readers treat a description as HTML, so plain text is escaped for that first; without
        // it "a < b" or a quoted tag in a post would be read as markup and lost.
        xml.writeTextElement(QStringLiteral("description"), item.text.toHtmlEscaped());
        for (const QString& tag : item.tags) {
            xml.writeTextElement(QStringLiteral("category"), tag);
        }
        xml.writeEndElement();
    }

    xml.writeEndElement();  // channel
    xml.writeEndElement();  // rss
    xml.writeEndDocument();
    return out;
}

QByteArray renderJsonFeed11(const storage::PublishTarget& target,
                            const QVector<storage::ExportArticle>& items) {
    QJsonArray arr;
    for (const storage::ExportArticle& item : items) {
        QJsonObject obj{
            {QStringLiteral("id"),
             item.guid.isEmpty() ? QStringLiteral("tide:%1").arg(item.id) : item.guid},
            {QStringLiteral("title"), item.title},
            {QStringLiteral("content_text"), item.text},
        };
        const QString link = safeHttpUrl(item.url);
        if (!link.isEmpty()) obj.insert(QStringLiteral("url"), link);
        if (item.publishedAt > 0) {
            obj.insert(QStringLiteral("date_published"), isoDate(item.publishedAt));
        }
        if (!item.author.isEmpty()) {
            obj.insert(QStringLiteral("authors"),
                       QJsonArray{QJsonObject{{QStringLiteral("name"), item.author}}});
        }
        if (!item.tags.isEmpty()) {
            QJsonArray tags;
            for (const QString& t : item.tags) tags.append(t);
            obj.insert(QStringLiteral("tags"), tags);
        }
        arr.append(obj);
    }

    const QJsonObject root{
        {QStringLiteral("version"), QStringLiteral("https://jsonfeed.org/version/1.1")},
        {QStringLiteral("title"),
         target.name.isEmpty() ? QStringLiteral("Tide Feed") : target.name},
        {QStringLiteral("items"), arr},
    };
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

QByteArray renderStandaloneHtml(const storage::PublishTarget& target,
                                const QVector<storage::ExportArticle>& items, qint64 buildEpoch) {
    QString html;
    html.reserve(items.size() * 320 + 1024);
    const QString title =
        (target.name.isEmpty() ? QStringLiteral("Tide Feed") : target.name).toHtmlEscaped();
    html += QStringLiteral(
        "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
        "<title>%1</title>"
        "<style>"
        "body{font-family:-apple-system,BlinkMacSystemFont,sans-serif;max-width:740px;"
        "margin:2rem auto;padding:0 1rem;line-height:1.6;color:#1d1d1f;background:#fff}"
        "@media(prefers-color-scheme:dark){body{color:#f5f5f7;background:#1c1c1e}"
        "a{color:#64d2ff}.meta{color:#98989d}article{border-color:#2c2c2e}}"
        "article{padding:1rem 0;border-bottom:1px solid #e5e5ea}"
        "h1{font-size:1.5rem;margin-bottom:.25rem}h2{font-size:1.1rem;margin:.25rem 0}"
        ".meta{font-size:.85rem;color:#6e6e73}p{margin:.4rem 0 0}"
        "</style></head><body><h1>%1</h1><p class=\"meta\">Updated %2</p>")
                .arg(title, isoDate(buildEpoch).toHtmlEscaped());

    for (const storage::ExportArticle& item : items) {
        const QString link = safeHttpUrl(item.url);
        html += QStringLiteral("<article><h2>");
        if (!link.isEmpty()) {
            html += QStringLiteral("<a href=\"%1\" rel=\"noopener noreferrer\">%2</a>")
                        .arg(link.toHtmlEscaped(), item.title.toHtmlEscaped());
        } else {
            html += item.title.toHtmlEscaped();
        }
        html += QStringLiteral("</h2><div class=\"meta\">%1")
                    .arg(item.feedTitle.toHtmlEscaped());
        if (item.publishedAt > 0) {
            html += QStringLiteral(" &middot; %1").arg(isoDate(item.publishedAt).toHtmlEscaped());
        }
        html += QStringLiteral("</div>");
        if (!item.text.isEmpty()) {
            html += QStringLiteral("<p>%1</p>").arg(item.text.toHtmlEscaped());
        }
        html += QStringLiteral("</article>");
    }
    html += QStringLiteral("</body></html>\n");
    return html.toUtf8();
}

QByteArray renderEmbedWidgetHtml(const storage::PublishTarget& target,
                                 const QVector<storage::ExportArticle>& items) {
    QString html;
    html.reserve(items.size() * 200 + 512);
    html += QStringLiteral(
                "<section class=\"tide-widget\" data-title=\"%1\">"
                "<style>.tide-widget{font-family:system-ui,sans-serif}"
                ".tide-widget ul{list-style:none;padding:0;margin:0}"
                ".tide-widget li{padding:.5rem 0;border-bottom:1px solid #e5e5ea}</style><ul>")
                .arg(target.name.toHtmlEscaped());
    for (const storage::ExportArticle& item : items) {
        const QString link = safeHttpUrl(item.url);
        html += QStringLiteral("<li>");
        if (!link.isEmpty()) {
            html += QStringLiteral("<a href=\"%1\" target=\"_blank\" rel=\"noopener noreferrer\">%2</a>")
                        .arg(link.toHtmlEscaped(), item.title.toHtmlEscaped());
        } else {
            html += item.title.toHtmlEscaped();
        }
        html += QStringLiteral("</li>");
    }
    html += QStringLiteral("</ul></section>\n");
    return html.toUtf8();
}

bool PublishService::isSafeOutputDir(const QString& path, QString* error) {
    return validateOutputDir(path, error);
}

PublishService::PublishService(storage::StorageEngine& engine, QObject* parent)
    : QObject(parent),
      engine_(engine),
      now_([] { return QDateTime::currentSecsSinceEpoch(); }) {
    timer_.setInterval(60'000);
    connect(&timer_, &QTimer::timeout, this, &PublishService::publishDueTargets);
    onChangeTimer_.setSingleShot(true);
    onChangeTimer_.setInterval(30'000);
    connect(&onChangeTimer_, &QTimer::timeout, this, &PublishService::publishChanged);
}

PublishService::~PublishService() {
    *alive_ = false;
    stop();
}

void PublishService::start() {
    if (!timer_.isActive()) timer_.start();
}

void PublishService::stop() {
    timer_.stop();
    onChangeTimer_.stop();
    changedIds_.clear();
}

QFuture<PublishSources> PublishService::sources() {
    return engine_.submit(storage::StoragePriority::Background, [](storage::StorageContext& ctx) {
        PublishSources out;
        QVector<Folder> folders;
        storage::FolderRepository(ctx.db).list(&folders);
        QHash<qint64, Folder> byId;
        for (const Folder& folder : std::as_const(folders)) byId.insert(folder.id, folder);
        for (const Folder& folder : std::as_const(folders)) {
            QString name = folder.name;
            std::optional<qint64> parent = folder.parentId;
            for (int depth = 0; parent && byId.contains(*parent) && depth < 32; ++depth) {
                name = byId.value(*parent).name + QStringLiteral(" / ") + name;
                parent = byId.value(*parent).parentId;
            }
            out.folders.append({folder.id, name});
        }
        QVector<Tag> tags;
        storage::TagRepository(ctx.db).list(&tags);
        for (const Tag& tag : std::as_const(tags)) out.tags.append({tag.id, tag.name});
        QVector<storage::SavedSearch> searches;
        storage::SavedSearchRepository(ctx.db).list(&searches);
        for (const storage::SavedSearch& search : std::as_const(searches)) {
            out.savedSearches.append({search.id, search.name});
        }
        return out;
    });
}

QFuture<QVector<storage::PublishTarget>> PublishService::targets() {
    return engine_.submit(storage::StoragePriority::Background,
                          [](storage::StorageContext& ctx) {
                              QVector<storage::PublishTarget> out;
                              storage::PublishTargetRepository repo(ctx.db);
                              repo.list(&out);
                              return out;
                          });
}

QFuture<qint64> PublishService::addTarget(const storage::PublishTarget& target) {
    QString err;
    if (!validateOutputDir(target.outputDir, &err)) {
        QPromise<qint64> p;
        p.start();
        p.addResult(0);
        p.finish();
        return p.future();
    }
    storage::PublishTarget copy = target;
    if (copy.createdAt == 0) copy.createdAt = now_();
    return engine_.submit(storage::StoragePriority::Background,
                          [copy](storage::StorageContext& ctx) -> qint64 {
                              storage::PublishTargetRepository repo(ctx.db);
                              qint64 id = 0;
                              if (repo.insert(copy, &id)) return 0;
                              return id;
                          });
}

QFuture<bool> PublishService::updateTarget(const storage::PublishTarget& target) {
    QString err;
    if (!validateOutputDir(target.outputDir, &err)) {
        QPromise<bool> p;
        p.start();
        p.addResult(false);
        p.finish();
        return p.future();
    }
    return engine_.submit(storage::StoragePriority::Background,
                          [target](storage::StorageContext& ctx) {
                              storage::PublishTargetRepository repo(ctx.db);
                              return !repo.update(target).has_value();
                          });
}

QFuture<bool> PublishService::removeTarget(qint64 targetId) {
    return engine_.submit(storage::StoragePriority::Background,
                          [targetId](storage::StorageContext& ctx) {
                              storage::PublishTargetRepository repo(ctx.db);
                              return !repo.remove(targetId).has_value();
                          });
}

QFuture<PublishResult> PublishService::publishTarget(qint64 targetId) {
    const qint64 now = now_();
    auto future = engine_.submit(
        storage::StoragePriority::Background,
        [targetId, now](storage::StorageContext& ctx) -> PublishResult {
            PublishResult res;
            res.targetId = targetId;

            storage::PublishTargetRepository targetRepo(ctx.db);
            storage::PublishTarget target;
            bool found = false;
            if (const auto err = targetRepo.get(targetId, &target, &found)) {
                res.error = err->message;
                return res;
            }
            if (!found) {
                res.error = QStringLiteral("Publish target not found");
                return res;
            }
            QString dirErr;
            if (!validateOutputDir(target.outputDir, &dirErr)) {
                res.error = dirErr;
                targetRepo.recordResult(targetId, now, res.error);
                return res;
            }

            QVector<qint64> ids;
            if (const QString problem = selectArticles(ctx.db, target, now, &ids);
                !problem.isEmpty()) {
                res.error = problem;
                targetRepo.recordResult(targetId, now, res.error);
                return res;
            }

            QVector<storage::ExportArticle> exported;
            if (!ids.isEmpty()) {
                storage::ArticleExportRepository exportRepo(ctx.db);
                if (auto err = exportRepo.load(ids, 2000, &exported)) {
                    res.error = err->message;
                    targetRepo.recordResult(targetId, now, res.error);
                    return res;
                }
            }

            QString writeErr;
            if (target.rss) {
                if (!writeConfinedAtomically(target.outputDir, QStringLiteral("feed.xml"),
                                             renderRss2Feed(target, exported, now), &writeErr)) {
                    res.error = writeErr;
                    targetRepo.recordResult(targetId, now, res.error);
                    return res;
                }
                res.filesWritten.append(QStringLiteral("feed.xml"));
            }
            if (target.jsonFeed) {
                if (!writeConfinedAtomically(target.outputDir, QStringLiteral("feed.json"),
                                             renderJsonFeed11(target, exported), &writeErr)) {
                    res.error = writeErr;
                    targetRepo.recordResult(targetId, now, res.error);
                    return res;
                }
                res.filesWritten.append(QStringLiteral("feed.json"));
            }
            if (target.html) {
                if (!writeConfinedAtomically(target.outputDir, QStringLiteral("index.html"),
                                             renderStandaloneHtml(target, exported, now),
                                             &writeErr)) {
                    res.error = writeErr;
                    targetRepo.recordResult(targetId, now, res.error);
                    return res;
                }
                res.filesWritten.append(QStringLiteral("index.html"));
                if (!writeConfinedAtomically(target.outputDir, QStringLiteral("embed.html"),
                                             renderEmbedWidgetHtml(target, exported), &writeErr)) {
                    res.error = writeErr;
                    targetRepo.recordResult(targetId, now, res.error);
                    return res;
                }
                res.filesWritten.append(QStringLiteral("embed.html"));
            }

            res.ok = true;
            res.itemCount = static_cast<int>(exported.size());
            targetRepo.recordResult(targetId, now, {});
            return res;
        });

    future.then(this, [this, alive = alive_](const PublishResult& res) {
        if (*alive) emit published(res);
    });
    return future;
}

void PublishService::publishDueTargets() {
    const qint64 now = now_();
    targets().then(this, [this, alive = alive_, now](const QVector<storage::PublishTarget>& list) {
        if (!*alive) return;
        for (const storage::PublishTarget& t : list) {
            if (!t.enabled || t.refresh != storage::PublishTarget::Refresh::Timer) continue;
            const qint64 interval = std::max(1, t.intervalMinutes) * 60LL;
            if (t.lastPublishedAt == 0 || (now - t.lastPublishedAt) >= interval) {
                publishTarget(t.id);
            }
        }
    });
}

void PublishService::articlesCommitted(const PostIngestEvent& event) {
    if (event.insertedIds.isEmpty() && event.updatedIds.isEmpty()) return;
    for (const qint64 id : event.insertedIds) changedIds_.insert(id);
    for (const qint64 id : event.updatedIds) changedIds_.insert(id);
    // Restarting the timer here would let a steady stream of commits postpone publishing for ever.
    if (!onChangeTimer_.isActive()) onChangeTimer_.start();
}

void PublishService::articlesEdited(const QVector<qint64>& articleIds) {
    if (articleIds.isEmpty()) return;
    edited_ = true;
    if (!onChangeTimer_.isActive()) onChangeTimer_.start();
}

void PublishService::publishChanged() {
    const QSet<qint64> changed = std::exchange(changedIds_, {});
    const bool edited = std::exchange(edited_, false);
    const qint64 now = now_();
    engine_
        .submit(storage::StoragePriority::Background,
                [changed, edited, now](storage::StorageContext& ctx) {
                    QVector<storage::PublishTarget> targets;
                    storage::PublishTargetRepository(ctx.db).list(&targets);
                    QVector<qint64> due;
                    for (const storage::PublishTarget& target : std::as_const(targets)) {
                        if (!target.enabled
                            || target.refresh != storage::PublishTarget::Refresh::OnChange) {
                            continue;
                        }
                        const bool all = target.source == storage::PublishTarget::Source::All;
                        bool relevant
                            = (all && !changed.isEmpty())
                              || (edited
                                  && (target.source == storage::PublishTarget::Source::Tag
                                      || target.source
                                             == storage::PublishTarget::Source::SavedSearch));
                        if (!relevant && !all) {
                            QVector<qint64> ids;
                            // A failure counts: publishing records it for the user to see.
                            relevant = !selectArticles(ctx.db, target, now, &ids).isEmpty()
                                       || std::any_of(ids.cbegin(), ids.cend(),
                                                      [&changed](qint64 id) {
                                                          return changed.contains(id);
                                                      });
                        }
                        if (relevant) due.append(target.id);
                    }
                    return due;
                })
        .then(this, [this, alive = alive_](const QVector<qint64>& due) {
            if (!*alive) return;
            for (const qint64 id : due) publishTarget(id);
        });
}

}  // namespace tide::services
