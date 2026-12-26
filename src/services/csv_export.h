// Exports any article view (scope + filter) to RFC 4180 CSV with formula-injection protection.
#pragma once

#include <QByteArray>
#include <QFuture>
#include <QString>
#include <QVector>

#include "core/types.h"
#include "storage/repositories/article_export_repository.h"
#include "storage/repositories/query_builder.h"

namespace tide::storage {
class StorageEngine;
}

namespace tide::services {

struct CsvExportResult {
    bool ok = false;
    int rowsWritten = 0;
    QString error;
};

// Pure CSV formatter; safe on any thread. Neutralizes spreadsheet formula prefixes (=, +, -, @).
QByteArray formatArticlesCsv(const QVector<storage::ExportArticle>& articles);

// Queries matching articles on the storage thread and writes an atomic UTF-8 CSV file.
QFuture<CsvExportResult> exportScopeToCsv(storage::StorageEngine& engine, const Scope& scope,
                                          const storage::PageFilter& filter,
                                          const QString& destinationPath,
                                          int maxRows = 50'000);

}  // namespace tide::services
