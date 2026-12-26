#include "services/csv_export.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QTimeZone>

#include "storage/repositories/article_repository.h"
#include "storage/storage_engine.h"

namespace tide::services {
namespace {

QString neutralizeFormula(const QString& field) {
    if (field.isEmpty()) return field;
    const QChar first = field.at(0);
    if (first == QLatin1Char('=') || first == QLatin1Char('+') || first == QLatin1Char('-')
        || first == QLatin1Char('@') || first == QLatin1Char('\t') || first == QLatin1Char('\r')) {
        return QLatin1Char('\'') + field;
    }
    return field;
}

QByteArray csvCell(const QString& raw) {
    QString value = neutralizeFormula(raw);
    const bool needsQuotes = value.contains(QLatin1Char(',')) || value.contains(QLatin1Char('"'))
                             || value.contains(QLatin1Char('\n'))
                             || value.contains(QLatin1Char('\r'));
    if (!needsQuotes) return value.toUtf8();
    value.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QByteArrayLiteral("\"") + value.toUtf8() + QByteArrayLiteral("\"");
}

QString formatIso(qint64 epochSeconds) {
    if (epochSeconds <= 0) return {};
    return QDateTime::fromSecsSinceEpoch(epochSeconds, QTimeZone::utc()).toString(Qt::ISODate);
}

}  // namespace

QByteArray formatArticlesCsv(const QVector<storage::ExportArticle>& articles) {
    QByteArray out;
    out.reserve(static_cast<qsizetype>(articles.size()) * 256 + 128);
    // UTF-8 BOM helps spreadsheet apps open international titles cleanly.
    out.append("\xEF\xBB\xBF");
    out.append("id,feed,title,url,author,published_at,read,starred,tags,note,summary\r\n");
    for (const storage::ExportArticle& a : articles) {
        out.append(QByteArray::number(a.id));
        out.append(',');
        out.append(csvCell(a.feedTitle));
        out.append(',');
        out.append(csvCell(a.title));
        out.append(',');
        out.append(csvCell(a.url));
        out.append(',');
        out.append(csvCell(a.author));
        out.append(',');
        out.append(csvCell(formatIso(a.publishedAt)));
        out.append(',');
        out.append(a.isRead ? "true" : "false");
        out.append(',');
        out.append(a.isStarred ? "true" : "false");
        out.append(',');
        out.append(csvCell(a.tags.join(QStringLiteral("; "))));
        out.append(',');
        out.append(csvCell(a.note));
        out.append(',');
        out.append(csvCell(a.text));
        out.append("\r\n");
    }
    return out;
}

QFuture<CsvExportResult> exportScopeToCsv(storage::StorageEngine& engine, const Scope& scope,
                                          const storage::PageFilter& filter,
                                          const QString& destinationPath, int maxRows) {
    return engine.submit(
        storage::StoragePriority::Background,
        [scope, filter, destinationPath, maxRows](storage::StorageContext& ctx) -> CsvExportResult {
            CsvExportResult result;
            if (destinationPath.trimmed().isEmpty()) {
                result.error = QStringLiteral("Destination path is empty");
                return result;
            }

            storage::ArticleRepository articles(ctx.db);
            QVector<qint64> ids;
            std::optional<KeysetCursor> cursor;
            const int pageSize = 500;
            while (ids.size() < maxRows) {
                ArticleQuery query;
                query.scope = scope;
                query.cursor = cursor;
                query.collapseDuplicates = false;
                query.limit = std::min(pageSize, maxRows - static_cast<int>(ids.size()));
                QVector<ArticleListItem> items;
                const auto err = articles.page(query, filter, 0, &items);
                if (err) {
                    result.error = err->message;
                    return result;
                }
                for (const ArticleListItem& item : items) ids.append(item.id);
                if (items.size() < query.limit) break;
                const ArticleListItem& last = items.constLast();
                cursor = KeysetCursor::forDate(last.publishedAt, last.id);
            }

            QVector<storage::ExportArticle> exported;
            if (!ids.isEmpty()) {
                storage::ArticleExportRepository exportRepo(ctx.db);
                if (const auto err = exportRepo.load(ids, 2000, &exported)) {
                    result.error = err->message;
                    return result;
                }
            }

            const QFileInfo info(destinationPath);
            if (!QDir().mkpath(info.absolutePath())) {
                result.error = QStringLiteral("Could not create destination directory");
                return result;
            }

            QSaveFile file(destinationPath);
            if (!file.open(QIODevice::WriteOnly)) {
                result.error = file.errorString();
                return result;
            }
            const QByteArray csv = formatArticlesCsv(exported);
            if (file.write(csv) != csv.size() || !file.commit()) {
                result.error = file.errorString();
                return result;
            }

            result.ok = true;
            result.rowsWritten = static_cast<int>(exported.size());
            return result;
        });
}

}  // namespace tide::services
