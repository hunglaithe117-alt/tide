// Small helpers shared by the ingest, extraction, duplicate, export and AI rule suites.
#pragma once

#include <QFuture>
#include <QString>
#include <QVector>

#include <stdexcept>

#include "platform/interfaces/keychain_bridge.h"
#include "storage/repositories/article_repository.h"
#include "storage/repositories/statement.h"
#include "support/local_http_fixture.h"
#include "support/sanitizer.h"
#include "support/storage_fixture.h"

namespace tide::test {

template <typename T>
T finished(QFuture<T> future) {
    if (!waitFor([&future] { return future.isFinished(); }, 10'000 * kTimeScale)) {
        throw std::runtime_error("the future did not finish in time");
    }
    if (future.resultCount() == 0) throw std::runtime_error("the future was canceled");
    return future.result();
}

// Every row of a one-column query.
inline QStringList column(StorageFixture& fixture, const QString& sql) {
    return fixture.run([&](storage::StorageContext& context) {
        const QByteArray text = sql.toUtf8();
        storage::Statement statement(context.db, text.constData(), "test query");
        StorageFixture::check(statement.failure());
        QStringList out;
        bool row = false;
        while (true) {
            StorageFixture::check(statement.step(&row));
            if (!row) return out;
            out.append(statement.text(0));
        }
    });
}

inline QString scalar(StorageFixture& fixture, const QString& sql) {
    return column(fixture, sql).value(0);
}

inline void execute(StorageFixture& fixture, const QString& sql) { column(fixture, sql); }

inline qint64 addArticle(StorageFixture& fixture, qint64 feedId, storage::IngestArticle article,
                         qint64 fetchedAt = 1'798'000'000) {
    return fixture.run([&](storage::StorageContext& context) {
        storage::UpsertOutcome outcome;
        StorageFixture::check(storage::ArticleRepository(context.db).upsert(
            feedId, article, fetchedAt, 0, &outcome));
        return outcome.id;
    });
}

inline storage::IngestArticle article(const QString& guid, const QString& title,
                                      const QString& text = QStringLiteral("Body")) {
    storage::IngestArticle out;
    out.guid = guid;
    out.url = QStringLiteral("https://example.com/") + guid;
    out.title = title;
    out.summary = text;
    out.contentHtml = QStringLiteral("<p>%1</p>").arg(text);
    out.contentText = text;
    out.wordCount = static_cast<int>(text.split(QLatin1Char(' '), Qt::SkipEmptyParts).size());
    out.hash = guid;
    out.publishedAt = 1'798'000'000;
    return out;
}

inline Feed feedNamed(const QString& name) {
    Feed feed;
    feed.url = QStringLiteral("https://%1.example.com/rss").arg(name);
    feed.title = name;
    return feed;
}

class NoKeychain final : public platform::IKeychainBridge {
public:
    bool setSecret(const QString&, const QString&, QString*) override { return true; }
    std::optional<QString> getSecret(const QString&, QString*) const override {
        return std::nullopt;
    }
    bool deleteSecret(const QString&, QString*) override { return true; }
};

}  // namespace tide::test
