#include "services/sources/http_source.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QPromise>
#include <QThreadPool>

#include "core/url.h"
#include "net/http_fetcher.h"
#include "services/feed_finder.h"
#include "services/sources/source_parser.h"

namespace tide::services {
QFuture<net::FetchResult> HttpSourceAdapter::fetch(const Feed& feed, net::FetchRequest request) {
    const bool isPlainFeed = feed.sourceKind == SourceKind::Rss;
    return fetcher_.fetch(std::move(request)).then([isPlainFeed](net::FetchResult result) {
        // The address of these feeds is built from an account, not chosen by a publisher. Following
        // a move, to a consent page for example, would lose it.
        if (!isPlainFeed) result.permanentRedirect = false;
        return result;
    });
}

QFuture<SourceResolveResult> resolvedWith(SourceResolveResult result) {
    QPromise<SourceResolveResult> promise;
    promise.start();
    QFuture<SourceResolveResult> future = promise.future();
    promise.addResult(std::move(result));
    promise.finish();
    return future;
}

SourceResolveResult resolveError(const QString& message) {
    SourceResolveResult result;
    result.error = message;
    return result;
}

QFuture<net::FetchResult> lookUp(net::HttpFetcher& fetcher, const QUrl& url,
                                 const QString& accept) {
    net::FetchRequest request;
    request.lane = net::FetchLane::Interactive;
    request.kind = FetchKind::Discovery;
    request.url = url;
    request.acceptHeader = accept;
    request.maxBytes = net::kArticleMaxBytes;
    request.hardTimeoutMs = 20'000;
    return fetcher.fetch(std::move(request));
}

QFuture<SourceResolveResult> previewSubscription(net::HttpFetcher& fetcher,
                                                 SourceSubscription subscription) {
    net::FetchRequest request;
    request.lane = net::FetchLane::Interactive;
    request.url = QUrl(subscription.url);
    request.hardTimeoutMs = 20'000;
    return fetcher.fetch(std::move(request))
        .then(QThreadPool::globalInstance(),
              [subscription](const net::FetchResult& response) mutable {
                  SourceResolveResult result;
                  if (response.status == net::FetchStatus::Canceled) {
                      result.status = SourceResolveStatus::Canceled;
                      return result;
                  }
                  result.error = fetchErrorText(response);
                  if (!result.error.isEmpty()) return result;

                  Feed feed;
                  feed.url = subscription.url;
                  feed.sourceKind = subscription.kind;
                  feed.sourceConfigJson = subscription.configJson;
                  ParsedSource parsed =
                      parseSource(feed, response, QDateTime::currentSecsSinceEpoch());
                  if (!parsed.ok()) {
                      result.error = parsed.error;
                      return result;
                  }
                  if (!parsed.feed.title.isEmpty()) subscription.title = parsed.feed.title;
                  if (!parsed.feed.siteUrl.isEmpty()) {
                      subscription.siteUrl = parsed.feed.siteUrl.toString();
                  }
                  result.status = SourceResolveStatus::Ok;
                  result.subscription = std::move(subscription);
                  result.preview = std::move(parsed.feed);
                  return result;
              });
}

QString fetchErrorText(const net::FetchResult& response) {
    switch (response.status) {
        case net::FetchStatus::Ok: return {};
        case net::FetchStatus::HttpError:
            switch (response.httpStatus) {
                case 400:
                case 404:
                case 410: return SourceText::tr("Nothing was found under this name or address.");
                case 401:
                case 403: return SourceText::tr("The site refused access. The page may be private.");
                case 429: return SourceText::tr("The site asks to wait before trying again.");
                default: break;
            }
            return SourceText::tr("The site answered with error %1.").arg(response.httpStatus);
        case net::FetchStatus::Canceled: return SourceText::tr("Canceled.");
        default: break;
    }
    return response.errorMessage.isEmpty() ? SourceText::tr("The site could not be reached.")
                                           : response.errorMessage;
}

QVector<SourceFieldError> missingFields(const SourceForm& form, const SourceValues& values) {
    QVector<SourceFieldError> errors;
    for (const SourceField& field : form.fields) {
        const QString value = values.value(field.key).trimmed();
        if (value.isEmpty()) {
            if (field.required && field.defaultValue.isEmpty()) {
                errors.append({field.key, SourceText::tr("Fill in this field.")});
            }
            continue;
        }
        if (field.type == SourceFieldType::Number) {
            bool ok = false;
            const int number = value.toInt(&ok);
            if (!ok || number < field.minimum || number > field.maximum) {
                errors.append({field.key, SourceText::tr("Enter a number from %1 to %2.")
                                              .arg(field.minimum)
                                              .arg(field.maximum)});
            }
        }
    }
    return errors;
}

std::optional<QJsonObject> configObject(const QString& json) {
    const QJsonDocument document = QJsonDocument::fromJson(json.toUtf8());
    if (!document.isObject()) return std::nullopt;
    return document.object();
}

QString configText(const QJsonObject& object) {
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

QUrl urlAt(const QUrl& origin, const QString& path) {
    QUrl url = origin;
    url.setPath(path);
    return url;
}

QUrl webUrlFrom(const QString& input) { return FeedFinder::urlFromInput(input); }

bool isHost(const QUrl& url, const char* host) {
    const QString actual = url.host().toLower();
    const QLatin1String wanted(host);
    return actual == wanted || (actual.endsWith(wanted)
                                && actual.at(actual.size() - wanted.size() - 1) == QLatin1Char('.'));
}

QStringList pathParts(const QUrl& url) {
    return url.path().split(QLatin1Char('/'), Qt::SkipEmptyParts);
}

QString imageHtml(const QUrl& image, const QUrl& target, const QString& description) {
    if (image.isEmpty()) return {};
    QString html = QStringLiteral("<img src=\"%1\" alt=\"%2\">")
                       .arg(image.toString(QUrl::FullyEncoded).toHtmlEscaped(),
                            description.toHtmlEscaped());
    if (!target.isEmpty()) {
        html = QStringLiteral("<a href=\"%1\">%2</a>")
                   .arg(target.toString(QUrl::FullyEncoded).toHtmlEscaped(), html);
    }
    return QLatin1String("<p>") + html + QLatin1String("</p>");
}

}  // namespace tide::services
