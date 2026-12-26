// OPML as a value: parsing and writing, with no database and no files.
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

namespace tide::services {

inline constexpr qsizetype kMaxOpmlBytes = 10 * 1024 * 1024;

// Folders are listed parents first and refer to their parent by index, so nothing here recurses.
struct OpmlFolder {
    int parent = -1;  // Index into OpmlDocument::folders; -1 = top level.
    QString name;
};

struct OpmlFeed {
    int folder = -1;      // Index into OpmlDocument::folders; -1 = no folder.
    QString title;        // Publisher's title; never empty after parsing.
    QString customTitle;  // The user's own name for the feed, when it differs.
    QString url;
    QString siteUrl;
};

// A feed that was not imported. It carries everything a retry needs, so the user can correct
// `url` and send the item back through OpmlService::retryFailed().
struct OpmlFailure {
    QString title;
    QString url;
    QString reason;  // User-facing.
    QString customTitle;
    QString siteUrl;
    QStringList folderPath;  // Outermost first, at most core::kMaxFolderDepth names.
};

struct OpmlDocument {
    QString title;
    qint64 createdAt = 0;  // Epoch seconds, written as dateCreated; 0 leaves it out.
    QVector<OpmlFolder> folders;
    QVector<OpmlFeed> feeds;
};

struct OpmlParseResult {
    OpmlDocument document;
    QVector<OpmlFailure> failures;
    QString error;  // Set when the file as a whole is unusable; the other fields are then empty.

    bool ok() const noexcept { return error.isEmpty(); }
};

// Every feed in the result has a valid http(s) URL and every folder is within
// core::kMaxFolderDepth. Outlines that break either rule become failures. Duplicate feeds are
// kept: only the import can tell which one is already subscribed.
OpmlParseResult parseOpml(const QByteArray& bytes);

// The document of a retry: the same checks as parseOpml(), applied to failed items.
OpmlParseResult opmlFromFailures(const QVector<OpmlFailure>& items);

// UTF-8 OPML 2.0. A folder whose parent chain is broken is written at the top level, so no feed is
// ever left out.
QByteArray serializeOpml(const OpmlDocument& document);

}  // namespace tide::services
