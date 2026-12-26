#include "services/native_host.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QProcess>
#include <QPromise>
#include <QUrl>

#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

#include "core/url.h"
#include "services/library.h"
#include "services/navigation_router.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/feed_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/library_repository.h"
#include "storage/repositories/statement.h"
#include "storage/repositories/transaction.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

constexpr qsizetype kMaxSubscribedUrlsBytes = 256 * 1024;

QFuture<QJsonObject> readyObject(QJsonObject obj) {
    QPromise<QJsonObject> promise;
    promise.start();
    promise.addResult(std::move(obj));
    promise.finish();
    return promise.future();
}

QJsonObject errorReply(const QString& message, const QString& code = {}) {
    QJsonObject obj{
        {QStringLiteral("ok"), false},
        {QStringLiteral("error"), message},
    };
    if (!code.isEmpty()) obj.insert(QStringLiteral("code"), code);
    return obj;
}

QString appVersion() {
    const QString v = QCoreApplication::applicationVersion();
    return v.isEmpty() ? QStringLiteral("0.1.0") : v;
}

QJsonArray serializeFolders(const QVector<Folder>& folders) {
    QJsonArray out;
    for (const Folder& f : folders) {
        QJsonObject row{
            {QStringLiteral("id"), f.id},
            {QStringLiteral("name"), f.name},
        };
        if (f.parentId.has_value()) {
            row.insert(QStringLiteral("parentId"), *f.parentId);
        } else {
            row.insert(QStringLiteral("parentId"), QJsonValue::Null);
        }
        out.append(row);
    }
    return out;
}

// Lightweight feed summary query (skips icon_blob and large metadata columns).
std::optional<storage::StorageError> countFeedsAndUnread(storage::Database& db, int* feedCount,
                                                         int* unreadCount) {
    *feedCount = 0;
    *unreadCount = 0;
    {
        storage::Statement stmt(db, "SELECT COUNT(*) FROM feed", "native host feed count");
        if (auto err = stmt.failure()) return err;
        bool row = false;
        if (auto err = stmt.step(&row)) return err;
        if (row) *feedCount = stmt.integer(0);
    }
    {
        storage::Statement stmt(db, "SELECT COUNT(*) FROM article WHERE is_read = 0",
                                "native host unread count");
        if (auto err = stmt.failure()) return err;
        bool row = false;
        if (auto err = stmt.step(&row)) return err;
        if (row) *unreadCount = stmt.integer(0);
    }
    return std::nullopt;
}

QJsonObject buildAddFeedReply(const Feed& feed, bool existed, const QString& mode) {
    const QString canonicalKey =
        feed.urlKey.isEmpty() ? core::canonicalUrlKey(feed.url) : feed.urlKey;
    QJsonObject obj{
        {QStringLiteral("ok"), true},
        {QStringLiteral("existed"), existed},
        {QStringLiteral("feedId"), feed.id},
        {QStringLiteral("url"), feed.url},
        {QStringLiteral("canonicalKey"), canonicalKey},
        {QStringLiteral("title"), feed.displayTitle()},
        {QStringLiteral("mode"), mode},
    };
    if (feed.folderId.has_value()) {
        obj.insert(QStringLiteral("folderId"), *feed.folderId);
    }
    return obj;
}

bool parseOptionalFolderId(const QJsonObject& request, std::optional<qint64>* out,
                           QString* error) {
    *out = std::nullopt;
    if (!request.contains(QStringLiteral("folderId"))) return true;
    const QJsonValue val = request.value(QStringLiteral("folderId"));
    if (val.isUndefined() || val.isNull()) return true;
    if (!val.isDouble()) {
        if (error != nullptr) *error = QStringLiteral("Invalid folderId (expected positive integer)");
        return false;
    }
    const double d = val.toDouble();
    if (!std::isfinite(d) || std::floor(d) != d || d < 1.0
        || d > static_cast<double>(std::numeric_limits<qint64>::max())) {
        if (error != nullptr) *error = QStringLiteral("Invalid folderId (expected positive integer)");
        return false;
    }
    *out = static_cast<qint64>(d);
    return true;
}

bool readExact(FILE* stream, char* dst, size_t count, bool* eofAtStart, QString* error) {
    size_t offset = 0;
    while (offset < count) {
        const size_t n = std::fread(dst + offset, 1, count - offset, stream);
        if (n == 0) {
            if (std::feof(stream)) {
                if (offset == 0 && eofAtStart != nullptr) {
                    *eofAtStart = true;
                    return false;
                }
                if (error != nullptr) *error = QStringLiteral("Unexpected EOF reading native message");
                return false;
            }
            if (error != nullptr) *error = QStringLiteral("I/O error reading native message");
            return false;
        }
        offset += n;
    }
    return true;
}

quint32 readLeU32(const unsigned char* bytes) {
    return static_cast<quint32>(bytes[0])
         | (static_cast<quint32>(bytes[1]) << 8)
         | (static_cast<quint32>(bytes[2]) << 16)
         | (static_cast<quint32>(bytes[3]) << 24);
}

void writeLeU32(quint32 value, unsigned char* bytes) {
    bytes[0] = static_cast<unsigned char>(value & 0xFFu);
    bytes[1] = static_cast<unsigned char>((value >> 8) & 0xFFu);
    bytes[2] = static_cast<unsigned char>((value >> 16) & 0xFFu);
    bytes[3] = static_cast<unsigned char>((value >> 24) & 0xFFu);
}

}  // namespace

QByteArray encodeNativeMessage(const QJsonObject& message, QString* error) {
    const QByteArray body = QJsonDocument(message).toJson(QJsonDocument::Compact);
    if (static_cast<quint64>(body.size()) > kMaxNativeMessageBytes) {
        if (error != nullptr) {
            *error = QStringLiteral("Native message exceeds %1 bytes")
                         .arg(static_cast<int>(kMaxNativeMessageBytes));
        }
        return {};
    }
    QByteArray frame;
    frame.resize(4 + body.size());
    writeLeU32(static_cast<quint32>(body.size()),
               reinterpret_cast<unsigned char*>(frame.data()));
    std::memcpy(frame.data() + 4, body.constData(), static_cast<size_t>(body.size()));
    return frame;
}

bool decodeNativeMessage(const QByteArray& frame, QJsonObject* out, QString* error) {
    if (frame.size() < 4) {
        if (error != nullptr) *error = QStringLiteral("Native message frame shorter than 4 bytes");
        return false;
    }
    const quint32 len = readLeU32(reinterpret_cast<const unsigned char*>(frame.constData()));
    if (len > kMaxNativeMessageBytes) {
        if (error != nullptr) {
            *error = QStringLiteral("Native message length %1 exceeds limit").arg(len);
        }
        return false;
    }
    if (static_cast<quint64>(frame.size() - 4) != static_cast<quint64>(len)) {
        if (error != nullptr) {
            *error = QStringLiteral("Native message length mismatch (expected %1, got %2)")
                         .arg(len)
                         .arg(frame.size() - 4);
        }
        return false;
    }
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(frame.mid(4), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error != nullptr) {
            *error = QStringLiteral("Invalid JSON native message: %1")
                         .arg(parseError.error == QJsonParseError::NoError
                                  ? QStringLiteral("root value must be an object")
                                  : parseError.errorString());
        }
        return false;
    }
    if (out != nullptr) *out = doc.object();
    return true;
}

bool readNativeMessage(FILE* stream, QJsonObject* out, QString* error, bool* eof) {
    if (eof != nullptr) *eof = false;
    if (stream == nullptr) {
        if (error != nullptr) *error = QStringLiteral("Null input stream");
        return false;
    }
    unsigned char header[4]{};
    if (!readExact(stream, reinterpret_cast<char*>(header), 4, eof, error)) {
        return false;
    }
    const quint32 len = readLeU32(header);
    if (len > kMaxNativeMessageBytes) {
        if (error != nullptr) {
            *error = QStringLiteral("Incoming native message too large (%1 bytes)").arg(len);
        }
        return false;
    }
    QByteArray body;
    body.resize(static_cast<qsizetype>(len));
    if (len > 0 && !readExact(stream, body.data(), static_cast<size_t>(len), nullptr, error)) {
        return false;
    }
    QByteArray frame;
    frame.reserve(4 + body.size());
    frame.append(reinterpret_cast<const char*>(header), 4);
    frame.append(body);
    return decodeNativeMessage(frame, out, error);
}

bool writeNativeMessage(FILE* stream, const QJsonObject& message, QString* error) {
    if (stream == nullptr) {
        if (error != nullptr) *error = QStringLiteral("Null output stream");
        return false;
    }
    const QByteArray frame = encodeNativeMessage(message, error);
    if (frame.isEmpty()) return false;
    const size_t written = std::fwrite(frame.constData(), 1, static_cast<size_t>(frame.size()), stream);
    if (written != static_cast<size_t>(frame.size())) {
        if (error != nullptr) *error = QStringLiteral("Failed to write native message");
        return false;
    }
    if (std::fflush(stream) != 0) {
        if (error != nullptr) *error = QStringLiteral("Failed to flush native message");
        return false;
    }
    return true;
}

NativeHostHandler::NativeHostHandler(storage::StorageEngine& engine, Library* library, QString mode,
                                     OpenCallback openCallback, QObject* ownerContext)
    : engine_(engine),
      library_(library),
      mode_(std::move(mode)),
      openCallback_(std::move(openCallback)),
      ownerContext_(ownerContext) {}

QFuture<QJsonObject> NativeHostHandler::handleRequest(const QJsonObject& request) {
    const QString action = request.value(QStringLiteral("action")).toString().trimmed().toLower();
    if (action == QLatin1String("ping")) return handlePing();
    if (action == QLatin1String("status")) return handleStatus();
    if (action == QLatin1String("list_folders")) return handleListFolders();
    if (action == QLatin1String("list_feeds")) return handleListFeeds();
    if (action == QLatin1String("check_urls")) return handleCheckUrls(request);
    if (action == QLatin1String("add_feed")) return handleAddFeed(request);
    if (action == QLatin1String("open_app")) return handleOpenApp(request);
    return readyObject(errorReply(QStringLiteral("Unknown action '%1'").arg(action),
                                  QStringLiteral("unknown_action")));
}

QFuture<QJsonObject> NativeHostHandler::handlePing() {
    const QString mode = mode_;
    return engine_.submit(storage::StoragePriority::Interactive,
                          [mode](storage::StorageContext& ctx) {
                              int feedCount = 0;
                              int totalUnread = 0;
                              if (auto err = countFeedsAndUnread(ctx.db, &feedCount, &totalUnread)) {
                                  return errorReply(err->message);
                              }
                              return QJsonObject{
                                  {QStringLiteral("ok"), true},
                                  {QStringLiteral("mode"), mode},
                                  {QStringLiteral("version"), appVersion()},
                                  {QStringLiteral("feedCount"), feedCount},
                                  {QStringLiteral("unreadCount"), totalUnread},
                              };
                          });
}

QFuture<QJsonObject> NativeHostHandler::handleStatus() {
    const QString mode = mode_;
    return engine_.submit(storage::StoragePriority::Interactive,
                          [mode](storage::StorageContext& ctx) {
                              int feedCount = 0;
                              int totalUnread = 0;
                              if (auto err = countFeedsAndUnread(ctx.db, &feedCount, &totalUnread)) {
                                  return errorReply(err->message);
                              }
                              QVector<Folder> folders;
                              if (auto err = storage::FolderRepository(ctx.db).list(&folders)) {
                                  return errorReply(err->message);
                              }
                              QJsonArray subscribedUrls;
                              qsizetype usedBytes = 0;
                              bool truncated = false;
                              storage::Statement stmt(ctx.db, "SELECT url, url_key FROM feed",
                                                      "native host status urls");
                              if (auto err = stmt.failure()) return errorReply(err->message);
                              for (;;) {
                                  bool row = false;
                                  if (auto err = stmt.step(&row)) return errorReply(err->message);
                                  if (!row) break;
                                  const QString urlKey = stmt.text(1);
                                  const QString key =
                                      urlKey.isEmpty() ? core::canonicalUrlKey(stmt.text(0))
                                                       : urlKey;
                                  const qsizetype addBytes = key.toUtf8().size() + 3;
                                  if (usedBytes + addBytes > kMaxSubscribedUrlsBytes) {
                                      truncated = true;
                                      break;
                                  }
                                  usedBytes += addBytes;
                                  subscribedUrls.append(key);
                              }
                              QJsonObject out{
                                  {QStringLiteral("ok"), true},
                                  {QStringLiteral("mode"), mode},
                                  {QStringLiteral("version"), appVersion()},
                                  {QStringLiteral("feedCount"), feedCount},
                                  {QStringLiteral("unreadCount"), totalUnread},
                                  {QStringLiteral("folders"), serializeFolders(folders)},
                                  {QStringLiteral("subscribedUrls"), subscribedUrls},
                              };
                              if (truncated) {
                                  out.insert(QStringLiteral("subscribedUrlsTruncated"), true);
                              }
                              return out;
                          });
}

QFuture<QJsonObject> NativeHostHandler::handleListFolders() {
    return engine_.submit(storage::StoragePriority::Interactive,
                          [](storage::StorageContext& ctx) {
                              QVector<Folder> folders;
                              if (auto err = storage::FolderRepository(ctx.db).list(&folders)) {
                                  return errorReply(err->message);
                              }
                              return QJsonObject{
                                  {QStringLiteral("ok"), true},
                                  {QStringLiteral("folders"), serializeFolders(folders)},
                              };
                          });
}

QFuture<QJsonObject> NativeHostHandler::handleListFeeds() {
    return engine_.submit(storage::StoragePriority::Interactive,
                          [](storage::StorageContext& ctx) {
                              QHash<qint64, int> unread;
                              if (auto err = storage::ArticleRepository(ctx.db).unreadCounts(&unread)) {
                                  return errorReply(err->message);
                              }
                              storage::Statement stmt(
                                  ctx.db,
                                  "SELECT id, url, url_key, title, custom_title, folder_id, disabled "
                                  "FROM feed ORDER BY folder_id, position, id",
                                  "native host list feeds");
                              if (auto err = stmt.failure()) return errorReply(err->message);
                              QJsonArray arr;
                              for (;;) {
                                  bool row = false;
                                  if (auto err = stmt.step(&row)) return errorReply(err->message);
                                  if (!row) break;
                                  const qint64 id = stmt.integer64(0);
                                  const QString url = stmt.text(1);
                                  const QString urlKey = stmt.text(2);
                                  const QString title = stmt.text(3);
                                  const QString customTitle = stmt.text(4);
                                  const QString displayTitle =
                                      !customTitle.isEmpty() ? customTitle
                                      : !title.isEmpty()     ? title
                                                             : url;
                                  QJsonObject item{
                                      {QStringLiteral("id"), id},
                                      {QStringLiteral("title"), displayTitle},
                                      {QStringLiteral("url"), url},
                                      {QStringLiteral("urlKey"), urlKey},
                                      {QStringLiteral("unreadCount"), unread.value(id, 0)},
                                      {QStringLiteral("disabled"), stmt.boolean(6)},
                                  };
                                  if (!stmt.isNull(5)) {
                                      item.insert(QStringLiteral("folderId"), stmt.integer64(5));
                                  } else {
                                      item.insert(QStringLiteral("folderId"), QJsonValue::Null);
                                  }
                                  arr.append(item);
                              }
                              return QJsonObject{
                                  {QStringLiteral("ok"), true},
                                  {QStringLiteral("feeds"), arr},
                              };
                          });
}

QFuture<QJsonObject> NativeHostHandler::handleCheckUrls(const QJsonObject& request) {
    const QJsonArray rawUrls = request.value(QStringLiteral("urls")).toArray();
    QStringList urls;
    urls.reserve(qMin(rawUrls.size(), 100));
    for (const QJsonValue& val : rawUrls) {
        if (urls.size() >= 100) break;
        const QString u = val.toString().trimmed();
        if (!u.isEmpty()) urls.append(u);
    }
    return engine_.submit(
        storage::StoragePriority::Interactive,
        [urls](storage::StorageContext& ctx) {
            storage::FeedRepository repo(ctx.db);
            QJsonArray results;
            for (const QString& url : urls) {
                const QString key = core::canonicalUrlKey(url);
                Feed existing;
                bool found = false;
                if (!key.isEmpty()) {
                    if (auto err = repo.byUrlKey(key, &existing, &found)) {
                        return errorReply(err->message);
                    }
                }
                QJsonObject item{
                    {QStringLiteral("url"), url},
                    {QStringLiteral("canonicalKey"), key},
                    {QStringLiteral("subscribed"), found},
                };
                if (found) {
                    item.insert(QStringLiteral("feedId"), existing.id);
                    item.insert(QStringLiteral("title"), existing.displayTitle());
                }
                results.append(item);
            }
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("results"), results},
            };
        });
}

QFuture<QJsonObject> NativeHostHandler::handleAddFeed(const QJsonObject& request) {
    const QString rawUrl = request.value(QStringLiteral("url")).toString().trimmed();
    const QString urlKey = core::canonicalUrlKey(rawUrl);
    if (urlKey.isEmpty()) {
        return readyObject(errorReply(QStringLiteral("Invalid feed URL (must be http or https)"),
                                      QStringLiteral("invalid_url")));
    }

    QUrl parsed(rawUrl, QUrl::StrictMode);
    if (!parsed.isValid()) {
        return readyObject(errorReply(QStringLiteral("Invalid feed URL (must be http or https)"),
                                      QStringLiteral("invalid_url")));
    }
    const QString scheme = parsed.scheme().toLower();
    if (scheme != QLatin1String("http") && scheme != QLatin1String("https")) {
        return readyObject(errorReply(QStringLiteral("Only http and https feed URLs are allowed"),
                                      QStringLiteral("invalid_url")));
    }
    parsed.setFragment(QString());

    std::optional<qint64> folderId;
    QString folderParseErr;
    if (!parseOptionalFolderId(request, &folderId, &folderParseErr)) {
        return readyObject(errorReply(folderParseErr, QStringLiteral("invalid_folder")));
    }

    const QString normalizedUrl = parsed.toString(QUrl::FullyEncoded);
    const QString rawTitle = request.value(QStringLiteral("title")).toString().trimmed();
    const QString effectiveTitle = rawTitle.isEmpty() ? normalizedUrl : rawTitle;
    const QString siteUrl = request.value(QStringLiteral("siteUrl")).toString().trimmed();
    QString sanitizedSiteUrl;
    if (!siteUrl.isEmpty() && !core::canonicalUrlKey(siteUrl).isEmpty()) {
        QUrl siteParsed(siteUrl, QUrl::StrictMode);
        if (siteParsed.isValid()) {
            siteParsed.setFragment(QString());
            sanitizedSiteUrl = siteParsed.toString(QUrl::FullyEncoded);
        }
    }

    // Live desktop app path: goes through Library::addFeed so the sidebar updates immediately
    // and FetchScheduler fetches right away.
    if (library_ != nullptr) {
        Feed feed;
        feed.url = normalizedUrl;
        feed.urlKey = urlKey;
        feed.title = effectiveTitle;
        feed.siteUrl = sanitizedSiteUrl;
        feed.folderId = folderId;
        feed.sourceKind = SourceKind::Rss;

        storage::StorageEngine* enginePtr = &engine_;
        Library* lib = library_;
        const QString mode = mode_;
        const QPointer<QObject> owner(ownerContext_);
        QObject* ctxObj = ownerContext_ != nullptr ? ownerContext_ : engine_.storageSignals();
        const bool checkOwner = ownerContext_ != nullptr;

        auto readBackFeed = [enginePtr, feed, mode](const LibraryResult& res) {
            if (!res.ok()) return readyObject(errorReply(res.error));
            return enginePtr->submit(
                storage::StoragePriority::Interactive,
                [id = res.id, existed = res.existed, fallback = feed,
                 mode](storage::StorageContext& ctx) {
                    Feed stored;
                    bool found = false;
                    if (auto err = storage::FeedRepository(ctx.db).get(id, &stored, &found)) {
                        return errorReply(err->message);
                    }
                    if (!found) {
                        stored = fallback;
                        stored.id = id;
                    }
                    return buildAddFeedReply(stored, existed, mode);
                });
        };

        auto runAdd = [lib, owner, checkOwner, feed,
                       readBackFeed](const QString& folderErr) mutable {
            if (!folderErr.isEmpty()) {
                return readyObject(errorReply(folderErr, QStringLiteral("invalid_folder")));
            }
            if (checkOwner && owner.isNull()) {
                return readyObject(errorReply(QStringLiteral("Tide is shutting down")));
            }
            return lib->addFeed(feed).then(readBackFeed).unwrap();
        };

        if (!folderId.has_value()) {
            return lib->addFeed(feed).then(readBackFeed).unwrap();
        }

        auto checkFolder = engine_.submit(
            storage::StoragePriority::Interactive,
            [fid = *folderId](storage::StorageContext& ctx) {
                QVector<Folder> folders;
                if (auto err = storage::FolderRepository(ctx.db).list(&folders)) {
                    return QString(err->message);
                }
                for (const Folder& f : folders) {
                    if (f.id == fid) return QString();
                }
                return QStringLiteral("Selected folder does not exist");
            });
        if (ctxObj != nullptr) {
            return checkFolder.then(ctxObj, std::move(runAdd)).unwrap();
        }
        return checkFolder.then(std::move(runAdd)).unwrap();
    }

    // Headless direct DB path (Tide desktop app is closed).
    const QString mode = mode_;
    return engine_.submit(
        storage::StoragePriority::Interactive,
        [normalizedUrl, urlKey, effectiveTitle, sanitizedSiteUrl, folderId,
         mode](storage::StorageContext& ctx) {
            storage::Transaction tx(ctx.db, "native host add feed");
            if (auto err = tx.failure()) return errorReply(err->message);

            if (folderId.has_value()) {
                QVector<Folder> folders;
                if (auto err = storage::FolderRepository(ctx.db).list(&folders)) {
                    return errorReply(err->message);
                }
                bool folderExists = false;
                for (const Folder& f : folders) {
                    if (f.id == *folderId) {
                        folderExists = true;
                        break;
                    }
                }
                if (!folderExists) {
                    return errorReply(QStringLiteral("Selected folder does not exist"),
                                      QStringLiteral("invalid_folder"));
                }
            }

            storage::FeedRepository feedRepo(ctx.db);
            Feed existing;
            bool found = false;
            if (auto err = feedRepo.byUrlKey(urlKey, &existing, &found)) {
                return errorReply(err->message);
            }
            if (found) {
                return buildAddFeedReply(existing, true, mode);
            }

            const qint64 now = QDateTime::currentSecsSinceEpoch();
            Feed feed;
            feed.url = normalizedUrl;
            feed.urlKey = urlKey;
            feed.title = effectiveTitle;
            feed.siteUrl = sanitizedSiteUrl;
            feed.folderId = folderId;
            feed.sourceKind = SourceKind::Rss;
            feed.nextFetchAt = 0;  // Due immediately when Tide desktop app next opens.
            feed.createdAt = now;
            feed.updatedAt = now;

            qint64 newId = 0;
            if (auto err = feedRepo.insert(feed, &newId)) {
                return errorReply(err->message);
            }
            storage::PlaceResult placed{};
            if (auto err = storage::LibraryRepository(ctx.db)
                               .placeFeed(newId, feed.folderId, -1, &placed)) {
                return errorReply(err->message);
            }
            if (auto err = tx.commit()) return errorReply(err->message);

            feed.id = newId;
            return buildAddFeedReply(feed, false, mode);
        });
}

QFuture<QJsonObject> NativeHostHandler::handleOpenApp(const QJsonObject& request) {
    const QString target = request.value(QStringLiteral("target")).toString().trimmed();
    if (!target.isEmpty()) {
        const auto parsed = parseNavigationArgument(target);
        if (!parsed.has_value() || parsed->kind == NavigationKind::ImportOpml) {
            return readyObject(errorReply(QStringLiteral("Invalid tide:// target"),
                                          QStringLiteral("invalid_target")));
        }
    }
    if (openCallback_) {
        openCallback_(target);
        return readyObject(QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("launched"), true},
            {QStringLiteral("mode"), mode_},
        });
    }
    // Direct headless mode: launch the desktop app.
#if defined(Q_OS_MACOS)
    const QStringList args = target.isEmpty()
                                 ? QStringList{QStringLiteral("-b"), QStringLiteral("app.tide.reader")}
                                 : QStringList{target};
    const bool ok = QProcess::startDetached(QStringLiteral("/usr/bin/open"), args);
#else
    const QString exe = QCoreApplication::applicationFilePath();
    const QStringList args = target.isEmpty() ? QStringList{} : QStringList{target};
    const bool ok = !exe.isEmpty() && QProcess::startDetached(exe, args);
#endif
    return readyObject(QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("launched"), ok},
        {QStringLiteral("mode"), mode_},
    });
}

int runNativeHostStdio(const std::function<QJsonObject(const QJsonObject&)>& dispatch,
                       FILE* input, FILE* output) {
    while (true) {
        QJsonObject request;
        QString error;
        bool eof = false;
        if (!readNativeMessage(input, &request, &error, &eof)) {
            if (eof) return 0;
            QJsonObject errObj = errorReply(error, QStringLiteral("framing_error"));
            writeNativeMessage(output, errObj);
            return 1;
        }
        const QJsonObject response = dispatch(request);
        if (!writeNativeMessage(output, response)) {
            return 1;
        }
    }
}

}  // namespace tide::services
