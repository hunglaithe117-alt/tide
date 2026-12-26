#include "services/opml_cli.h"

#include <QFuture>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "services/opml_service.h"

namespace tide::services {
namespace {

QByteArray toJson(const ImportReport& report) {
    // Written by hand to keep the key order; QJsonObject sorts its keys.
    QByteArray json = "{\"imported\":" + QByteArray::number(report.importedCount) +
                      ",\"skipped\":" + QByteArray::number(report.skippedDuplicateCount) +
                      ",\"failed\":" + QByteArray::number(report.failedItems.size());
    if (!report.failedItems.isEmpty()) {
        QJsonArray items;
        for (const OpmlFailure& item : report.failedItems) {
            items.append(QJsonObject{
                {QStringLiteral("title"), item.title},
                {QStringLiteral("url"), item.url},
                {QStringLiteral("reason"), item.reason},
            });
        }
        const QByteArray encoded =
            QJsonDocument(QJsonObject{{QStringLiteral("failed_items"), items}})
                .toJson(QJsonDocument::Compact);
        json += "," + encoded.mid(1, encoded.size() - 2);
    }
    if (!report.ok()) {
        const QByteArray error = QJsonDocument(QJsonObject{{QStringLiteral("error"), report.error}})
                                     .toJson(QJsonDocument::Compact);
        json += "," + error.mid(1, error.size() - 2);
    }
    return json + "}";
}

}  // namespace

OpmlCliResult importOpmlFromCommandLine(storage::StorageEngine& engine, const QString& path) {
    OpmlService service(engine);
    QFuture<ImportReport> import = service.importFile(path);
    import.waitForFinished();
    ImportReport report;
    if (import.resultCount() > 0) {
        report = import.result();
    } else {
        report.error = QStringLiteral("The database closed during the import");
    }
    const bool clean = report.ok() && report.failedItems.isEmpty();
    return OpmlCliResult{clean ? 0 : 1, toJson(report)};
}

}  // namespace tide::services
