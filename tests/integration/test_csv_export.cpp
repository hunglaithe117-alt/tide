// CSV export of an article view: contents, paging past one query, filters and failures.
#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QFile>

#include "integration/area_helpers.h"
#include "services/csv_export.h"

namespace tide {
namespace {

using services::CsvExportResult;
using services::exportScopeToCsv;
using test::finished;

constexpr qint64 kBase = 1'798'000'000;

QByteArray read(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// Splits RFC 4180 text into rows of cells.
QVector<QStringList> parseCsv(QByteArray bytes) {
    if (bytes.startsWith("\xEF\xBB\xBF")) bytes.remove(0, 3);
    const QString text = QString::fromUtf8(bytes);
    QVector<QStringList> rows;
    QStringList row;
    QString cell;
    bool quoted = false;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (quoted) {
            if (c != QLatin1Char('"')) {
                cell += c;
            } else if (i + 1 < text.size() && text.at(i + 1) == c) {
                cell += c;
                ++i;
            } else {
                quoted = false;
            }
        } else if (c == QLatin1Char('"')) {
            quoted = true;
        } else if (c == QLatin1Char(',')) {
            row.append(std::exchange(cell, {}));
        } else if (c == QLatin1Char('\n')) {
            row.append(std::exchange(cell, {}));
            rows.append(std::exchange(row, {}));
        } else if (c != QLatin1Char('\r')) {
            cell += c;
        }
    }
    return rows;
}

void addMany(test::StorageFixture& fixture, qint64 feedId, int count) {
    fixture.run([&](storage::StorageContext& context) {
        storage::ArticleRepository repository(context.db);
        for (int i = 0; i < count; ++i) {
            storage::IngestArticle article =
                test::article(QStringLiteral("m%1").arg(i), QStringLiteral("Post %1").arg(i));
            article.publishedAt = kBase + i / 3;  // Several share a second.
            storage::UpsertOutcome outcome;
            test::StorageFixture::check(
                repository.upsert(feedId, article, kBase, 0, &outcome));
        }
        return true;
    });
}

}  // namespace

TEST_CASE("CSV export writes every row of a view once, newest first", "[csv_export]") {
    test::StorageFixture fixture;
    const qint64 feedId = fixture.addFeed(test::feedNamed(QStringLiteral("a")));
    addMany(fixture, feedId, 1234);
    const QString path = fixture.filePath(QStringLiteral("out/nested/all.csv"));

    const CsvExportResult result =
        finished(exportScopeToCsv(fixture.engine(), Scope::all(), {}, path));
    REQUIRE(result.ok);
    CHECK(result.rowsWritten == 1234);
    const QVector<QStringList> rows = parseCsv(read(path));
    REQUIRE(rows.size() == 1235);
    QSet<QString> ids;
    for (qsizetype i = 1; i < rows.size(); ++i) {
        REQUIRE(rows.at(i).size() == 11);
        ids.insert(rows.at(i).at(0));
    }
    CHECK(ids.size() == 1234);
    CHECK(rows.at(1).at(2) == QStringLiteral("Post 1233"));

    const CsvExportResult capped =
        finished(exportScopeToCsv(fixture.engine(), Scope::all(), {}, path, 501));
    CHECK(capped.rowsWritten == 501);
    CHECK(parseCsv(read(path)).size() == 502);
}

TEST_CASE("CSV export follows the view's scope and filter and keeps awkward text intact",
          "[csv_export]") {
    test::StorageFixture fixture;
    Feed renamed = test::feedNamed(QStringLiteral("a"));
    renamed.customTitle = QStringLiteral("My, \"own\" name");
    const qint64 a = fixture.addFeed(renamed);
    const qint64 b = fixture.addFeed(test::feedNamed(QStringLiteral("b")));
    storage::IngestArticle awkward =
        test::article(QStringLiteral("one"), QStringLiteral("Ti\u1ebfng Vi\u1ec7t \U0001F600"),
                      QStringLiteral("line1\nline2"));
    awkward.author = QStringLiteral("=cmd|' /C calc'!A0");
    const qint64 first = test::addArticle(fixture, a, awkward);
    const qint64 second = test::addArticle(
        fixture, b, test::article(QStringLiteral("two"), QStringLiteral("Read one")));
    const qint64 hidden = test::addArticle(
        fixture, b, test::article(QStringLiteral("three"), QStringLiteral("Hidden")));
    test::execute(fixture, QStringLiteral("UPDATE article SET is_read=1, is_starred=1 WHERE id=%1")
                               .arg(second));
    test::execute(fixture,
                  QStringLiteral("UPDATE article SET is_hidden=1 WHERE id=%1").arg(hidden));
    const QString path = fixture.filePath(QStringLiteral("view.csv"));

    const auto exported = [&](const Scope& scope, const storage::PageFilter& filter = {}) {
        const CsvExportResult result =
            finished(exportScopeToCsv(fixture.engine(), scope, filter, path));
        REQUIRE(result.ok);
        QStringList ids;
        const QVector<QStringList> rows = parseCsv(read(path));
        for (qsizetype i = 1; i < rows.size(); ++i) ids.append(rows.at(i).at(0));
        ids.sort();
        CHECK(result.rowsWritten == ids.size());
        return ids;
    };
    const QStringList firstOnly{QString::number(first)};
    const QStringList secondOnly{QString::number(second)};

    CHECK(exported(Scope::feed(a)) == firstOnly);
    const QStringList cells = parseCsv(read(path)).at(1);
    CHECK(cells.at(1) == QStringLiteral("My, \"own\" name"));
    CHECK(cells.at(2) == awkward.title);
    CHECK(cells.at(4) == QLatin1Char('\'') + awkward.author);
    CHECK(cells.at(10) == QStringLiteral("line1\nline2"));

    CHECK(exported(Scope::starred()) == secondOnly);
    CHECK(exported(Scope::unread()) == firstOnly);
    storage::PageFilter unreadOnly;
    unreadOnly.unreadOnly = true;
    CHECK(exported(Scope::all(), unreadOnly) == firstOnly);
    CHECK(exported(Scope::search(QStringLiteral("\"Read\""))) == secondOnly);
    CHECK(exported(Scope::all()).size() == 2);  // Hidden articles are not part of a view.
    CHECK(exported(Scope::feed(999)).isEmpty());  // A header row alone.
}

TEST_CASE("CSV export reports failures and leaves an existing file alone", "[csv_export]") {
    test::StorageFixture fixture;
    const QString path = fixture.filePath(QStringLiteral("keep.csv"));
    {
        QFile file(path);
        REQUIRE(file.open(QIODevice::WriteOnly));
        file.write("old");
    }

    CHECK_FALSE(finished(exportScopeToCsv(fixture.engine(), Scope::all(), {},
                                          QStringLiteral("  ")))
                    .ok);
    const QString directory = fixture.filePath(QStringLiteral("dir"));
    REQUIRE(QDir().mkpath(directory));
    const CsvExportResult onDirectory =
        finished(exportScopeToCsv(fixture.engine(), Scope::all(), {}, directory));
    CHECK_FALSE(onDirectory.ok);
    CHECK_FALSE(onDirectory.error.isEmpty());
    // A view the query cannot express fails before the file is touched.
    const CsvExportResult today =
        finished(exportScopeToCsv(fixture.engine(), Scope::today(), {}, path));
    CHECK_FALSE(today.ok);
    CHECK_FALSE(today.error.isEmpty());
    CHECK(read(path) == "old");
}

}  // namespace tide
