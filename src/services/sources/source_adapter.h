// Sources that need more than a feed address: what to ask the user, how to turn the answers into a
// subscription, and how to download it. source_parser.h turns the download into articles.
//
// An adapter never touches the database and never sanitizes HTML; the ingest pipeline does both.
#pragma once

#include <QFuture>
#include <QHash>
#include <QString>
#include <QUrl>
#include <QVector>

#include <optional>

#include "core/types.h"
#include "net/fetch_types.h"

namespace tide::services {

// What the Discover page needs to draw one source. Every text is translated and ready to show.

enum class SourceFieldType { Text, Password, Number, Choice, Toggle, Selector };

struct SourceChoice {
    QString value;
    QString label;
};

struct SourceField {
    QString key;  // Key in SourceValues.
    SourceFieldType type = SourceFieldType::Text;
    QString label;
    QString placeholder;  // An example, never a default.
    QString help;
    QString defaultValue;  // "true" or "false" for a Toggle.
    bool required = false;
    bool advanced = false;  // Fine to hide behind a disclosure.
    QVector<SourceChoice> choices;
    int minimum = 0;  // Number only.
    int maximum = 0;
};

enum class SourceGroup { Feeds, Social, More };

struct SourceForm {
    QString id;  // Stable, such as "youtube". Icons are looked up by it.
    SourceGroup group = SourceGroup::Feeds;
    QString title;
    QString description;
    QString submitLabel;
    QVector<SourceField> fields;
};

using SourceValues = QHash<QString, QString>;

struct SourceFieldError {
    QString key;
    QString message;
};

// A checked subscription, ready to become a feed row.
struct SourceSubscription {
    SourceKind kind = SourceKind::Rss;
    QString url;     // Feed::url.
    QString urlKey;  // Feed::urlKey. Use this one: not every source is identified by its URL.
    QString title;
    QString siteUrl;
    QString configJson;                      // Feed::sourceConfigJson. Never holds a secret.
    std::optional<int> pollIntervalMinutes;  // Suggested Feed::pollIntervalMinutes.
    // Goes to SourceRegistry::storeSecret() once the feed has an id. Do not keep a copy.
    QString secret;
};

enum class SourceResolveStatus {
    Ok,
    InvalidInput,  // See fieldErrors.
    Failed,        // `error` says why.
    Canceled
};

struct SourceResolveResult {
    SourceResolveStatus status = SourceResolveStatus::Failed;
    QVector<SourceFieldError> fieldErrors;
    QString error;
    SourceSubscription subscription;
    // What the first fetch returned. Show a few items, so the user sees that it works.
    ParsedFeed preview;

    bool ok() const { return status == SourceResolveStatus::Ok; }
};

class ISourceAdapter {
public:
    virtual ~ISourceAdapter() = default;

    virtual SourceForm form() const = 0;

    // The form's values for an address the user pasted, or nullopt when it belongs to no account
    // or page of this source.
    virtual std::optional<SourceValues> valuesFromInput(const QString& input) const = 0;

    // Checks without network access. Empty when resolve() is worth calling.
    virtual QVector<SourceFieldError> validate(const SourceValues& values) const = 0;

    // Looks the source up and fetches it once. Always yields a result. Call it on, and attach
    // continuations to, the UI thread; the future may finish on another one.
    virtual QFuture<SourceResolveResult> resolve(const SourceValues& values) = 0;

    // Same contract as SchedulerOptions::transport.
    virtual QFuture<net::FetchResult> fetch(const Feed& feed, net::FetchRequest request) = 0;
};

}  // namespace tide::services
