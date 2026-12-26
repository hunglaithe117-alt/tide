// Owns every source adapter, matches pasted addresses to the right adapter, stores/removes
// per-feed secrets in Keychain, and provides the transport function for FetchScheduler.
#pragma once

#include <QFuture>
#include <QHash>
#include <QString>
#include <QVector>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "core/types.h"
#include "net/fetch_types.h"
#include "services/sources/source_adapter.h"
#include "services/sources/source_options.h"

namespace tide::net {
class HttpFetcher;
}
namespace tide::platform {
class IKeychainBridge;
}

namespace tide::services {

struct DetectedSource {
    QString adapterId;
    SourceValues values;
};

class SourceRegistry {
public:
    SourceRegistry(net::HttpFetcher& fetcher, platform::IKeychainBridge* keychain,
                   SourceOptions options = {});
    ~SourceRegistry();

    SourceRegistry(const SourceRegistry&) = delete;
    SourceRegistry& operator=(const SourceRegistry&) = delete;

    QVector<SourceForm> forms() const;
    ISourceAdapter* adapter(const QString& id) const;
    ISourceAdapter* adapterForKind(SourceKind kind) const;

    // First specialized adapter whose valuesFromInput() recognizes `input`, if any.
    std::optional<DetectedSource> detect(const QString& input) const;

    // Dispatches a feed fetch to the right adapter (used as SchedulerOptions::transport).
    QFuture<net::FetchResult> fetch(const Feed& feed, net::FetchRequest request) const;
    std::function<QFuture<net::FetchResult>(const Feed&, net::FetchRequest)> transport() const;

    // Secret storage for adapters that require credentials (e.g. IMAP).
    bool storeSecret(SourceKind kind, qint64 feedId, const QString& secret, QString* error) const;
    bool removeSecret(SourceKind kind, qint64 feedId, QString* error) const;

private:
    void add(std::unique_ptr<ISourceAdapter> adapter, std::optional<SourceKind> kind = std::nullopt);

    net::HttpFetcher& fetcher_;
    platform::IKeychainBridge* const keychain_;
    std::vector<std::unique_ptr<ISourceAdapter>> adapters_;
    QHash<QString, ISourceAdapter*> byId_;
    QHash<int, ISourceAdapter*> byKind_;
};

}  // namespace tide::services
