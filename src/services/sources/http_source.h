// What every source that downloads over HTTP shares, and small helpers for adapters.
#pragma once

#include <QCoreApplication>
#include <QJsonObject>
#include <QStringList>

#include <functional>

#include "services/sources/source_adapter.h"

namespace tide::net {
class HttpFetcher;
}

namespace tide::services {

// Translations for code outside a QObject.
struct SourceText {
    Q_DECLARE_TR_FUNCTIONS(Sources)
};

class HttpSourceAdapter : public ISourceAdapter {
public:
    QFuture<net::FetchResult> fetch(const Feed& feed, net::FetchRequest request) override;

protected:
    explicit HttpSourceAdapter(net::HttpFetcher& fetcher) : fetcher_(fetcher) {}

    net::HttpFetcher& fetcher_;
};

// Fetches the subscription once, as the scheduler would, and reads its title and items.
QFuture<SourceResolveResult> previewSubscription(net::HttpFetcher& fetcher,
                                                 SourceSubscription subscription);

// Downloads a page or an API answer that leads to the feed.
QFuture<net::FetchResult> lookUp(net::HttpFetcher& fetcher, const QUrl& url, const QString& accept);

QFuture<SourceResolveResult> resolvedWith(SourceResolveResult result);
SourceResolveResult resolveError(const QString& message);

// A sentence for the user, or an empty string for a 2xx response.
QString fetchErrorText(const net::FetchResult& response);

// The fields of `form` that are filled in incorrectly as far as their type can tell.
QVector<SourceFieldError> missingFields(const SourceForm& form, const SourceValues& values);

// A source_config_json object, or nullopt when it is damaged.
std::optional<QJsonObject> configObject(const QString& json);
QString configText(const QJsonObject& object);

// `path` with the scheme, host and port of `origin`.
QUrl urlAt(const QUrl& origin, const QString& path);

// The pasted text as a web address, with "https://" added when it is missing. Invalid otherwise.
QUrl webUrlFrom(const QString& input);
// "www.youtube.com", "m.youtube.com" and "youtube.com" all match "youtube.com".
bool isHost(const QUrl& url, const char* host);
QStringList pathParts(const QUrl& url);

// An image that links to `target` when that is set.
QString imageHtml(const QUrl& image, const QUrl& target, const QString& description = {});

}  // namespace tide::services
