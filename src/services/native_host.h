// Chrome Native Messaging host protocol handler for Tide (`Tide --native-host`).
//
// Communicates over stdin/stdout using Chrome's 4-byte little-endian length-prefixed UTF-8 JSON
// framing. Works both when Tide's GUI app is running (forwarded via SingleInstanceGuard RPC for
// live sidebar updates and immediate fetching) and when Tide is closed (opens tide.db headlessly,
// answers the request, and releases the lock immediately).
#pragma once

#include <QFuture>
#include <QJsonObject>
#include <QString>

#include <cstdint>
#include <cstdio>
#include <functional>

namespace tide::storage {
class StorageEngine;
}

class QObject;

namespace tide::services {

class Library;

inline constexpr quint32 kMaxNativeMessageBytes = 1024 * 1024;  // Chrome's 1 MB host->browser limit.
inline constexpr const char* kChromeExtensionId = "eojdfdhnlipeejekipgciaedpfciafam";
inline constexpr const char* kNativeHostName = "app.tide.reader";

// Reads one 4-byte LE length-prefixed UTF-8 JSON object from `stream`.
// Sets `*eof = true` and returns false when the stream is cleanly at EOF before any byte is read.
bool readNativeMessage(FILE* stream, QJsonObject* out, QString* error, bool* eof = nullptr);

// Writes one 4-byte LE length-prefixed compact UTF-8 JSON object to `stream` and flushes.
bool writeNativeMessage(FILE* stream, const QJsonObject& message, QString* error = nullptr);

// Pure byte-level framing helpers (used by both stdio I/O and unit tests).
QByteArray encodeNativeMessage(const QJsonObject& message, QString* error = nullptr);
bool decodeNativeMessage(const QByteArray& frame, QJsonObject* out, QString* error = nullptr);

// Handles Chrome extension JSON requests against Tide's StorageEngine (and optional live Library).
//
// Supported actions:
//   ping         -> { ok, mode, version, feedCount, unreadCount }
//   status       -> { ok, mode, version, feedCount, unreadCount, folders, subscribedUrls }
//   list_folders -> { ok, folders }
//   list_feeds   -> { ok, feeds }
//   check_urls   -> { ok, results: [{ url, canonicalKey, subscribed, feedId, title }] }
//   add_feed     -> { ok, existed, feedId, title, url, canonicalKey, folderId }
//   open_app     -> { ok, launched } (in app mode, invokes `openCallback`)
class NativeHostHandler {
public:
    using OpenCallback = std::function<void(const QString& target)>;

    NativeHostHandler(storage::StorageEngine& engine, Library* library, QString mode,
                      OpenCallback openCallback = {}, QObject* ownerContext = nullptr);

    QFuture<QJsonObject> handleRequest(const QJsonObject& request);

private:
    QFuture<QJsonObject> handlePing();
    QFuture<QJsonObject> handleStatus();
    QFuture<QJsonObject> handleListFolders();
    QFuture<QJsonObject> handleListFeeds();
    QFuture<QJsonObject> handleCheckUrls(const QJsonObject& request);
    QFuture<QJsonObject> handleAddFeed(const QJsonObject& request);
    QFuture<QJsonObject> handleOpenApp(const QJsonObject& request);

    storage::StorageEngine& engine_;
    Library* library_ = nullptr;
    QString mode_;
    OpenCallback openCallback_;
    QObject* ownerContext_ = nullptr;
};

// Runs a synchronous native messaging loop on stdin/stdout using `dispatch` for each request.
// Returns 0 on clean EOF, non-zero on framing or I/O error.
int runNativeHostStdio(const std::function<QJsonObject(const QJsonObject&)>& dispatch,
                       FILE* input = stdin, FILE* output = stdout);

}  // namespace tide::services
