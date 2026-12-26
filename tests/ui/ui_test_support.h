// Helpers shared by the widget tests: waiting, seeding a database, and answering the menus and
// dialogs that block while they are open.
#pragma once

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QElapsedTimer>
#include <QMenu>
#include <QTest>
#include <QTimer>

#include <functional>
#include <memory>

#include "storage/repositories/article_repository.h"
#include "storage/repositories/folder_repository.h"
#include "storage/repositories/statement.h"
#include "storage/repositories/tag_repository.h"
#include "support/sanitizer.h"
#include "support/storage_fixture.h"

#include <catch2/catch_tostring.hpp>

namespace Catch {

template <>
struct StringMaker<QString> {
    static std::string convert(const QString& value) { return '"' + value.toStdString() + '"'; }
};

}  // namespace Catch

namespace tide::test {

inline bool waitUntil(const std::function<bool()>& condition, int timeoutMs = 4000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs * kTimeScale) return false;
        QTest::qWait(5);
    }
    return true;
}

// Waits until everything queued on the storage thread so far has run and its results and signals
// have reached this thread.
inline void settle(StorageFixture& fixture) {
    for (int i = 0; i < 3; ++i) {
        fixture.run([](storage::StorageContext&) { return true; });
        QTest::qWait(5);
    }
}

struct ArticleSeed {
    QString title;
    qint64 publishedAt = 0;
    QString hash{};    // Defaults to the title. Equal hashes in different feeds are duplicates.
    QString text{};    // Defaults to the title.
    QString html{};    // Defaults to the text in a paragraph.
    bool hidden = false;
};

// Stores one article. With `announce` the views hear about it, as after a fetch.
inline qint64 addArticle(StorageFixture& fixture, qint64 feedId, const ArticleSeed& seed,
                         bool announce = false) {
    return fixture.run([&](storage::StorageContext& context) {
        storage::IngestArticle article;
        article.guid = seed.title;
        article.url = QStringLiteral("https://example.com/") + QString::number(qHash(seed.title));
        article.title = seed.title;
        article.hash = seed.hash.isEmpty() ? seed.title : seed.hash;
        article.contentText = seed.text.isEmpty() ? seed.title : seed.text;
        article.summary = article.contentText;
        article.contentHtml = seed.html.isEmpty()
                                  ? QStringLiteral("<p>%1</p>").arg(article.contentText)
                                  : seed.html;
        article.publishedAt = seed.publishedAt;
        storage::UpsertOutcome outcome;
        StorageFixture::check(storage::ArticleRepository(context.db)
                                  .upsert(feedId, article, seed.publishedAt, 0, &outcome));
        // Rule actions are the ingestor's to apply, so hiding is done here.
        if (seed.hidden) {
            StorageFixture::check(
                storage::ArticleRepository(context.db).setHidden(outcome.id, true));
        }
        if (announce) context.deltas.inserted({outcome.id});
        return outcome.id;
    });
}

inline qint64 addFeed(StorageFixture& fixture, const QString& title,
                      std::optional<qint64> folderId = std::nullopt) {
    Feed feed;
    feed.title = title;
    feed.url = QStringLiteral("https://feeds.example/") + QString::number(qHash(title));
    feed.folderId = folderId;
    return fixture.addFeed(feed);
}

inline qint64 addFolder(StorageFixture& fixture, const QString& name,
                        std::optional<qint64> parentId = std::nullopt) {
    return fixture.run([&](storage::StorageContext& context) {
        Folder folder;
        folder.name = name;
        folder.parentId = parentId;
        qint64 id = 0;
        StorageFixture::check(storage::FolderRepository(context.db).insert(folder, &id));
        return id;
    });
}

inline qint64 addTag(StorageFixture& fixture, const QString& name) {
    return fixture.run([&](storage::StorageContext& context) {
        qint64 id = 0;
        StorageFixture::check(storage::TagRepository(context.db).insert(name, {}, &id));
        return id;
    });
}

inline void attachTag(StorageFixture& fixture, qint64 articleId, qint64 tagId) {
    fixture.run([&](storage::StorageContext& context) {
        StorageFixture::check(storage::TagRepository(context.db).attach(articleId, tagId));
        return true;
    });
}

inline QStringList tagsOf(StorageFixture& fixture, qint64 articleId) {
    return fixture.run([&](storage::StorageContext& context) {
        QVector<Tag> tags;
        StorageFixture::check(
            storage::TagRepository(context.db).tagsForArticle(articleId, &tags));
        QStringList names;
        for (const Tag& tag : tags) names.append(tag.name);
        names.sort();
        return names;
    });
}

inline int countRows(StorageFixture& fixture, const char* sql) {
    return fixture.run([&](storage::StorageContext& context) {
        storage::Statement statement(context.db, sql, "count");
        bool row = false;
        StorageFixture::check(statement.step(&row));
        return row ? static_cast<int>(statement.integer64(0)) : -1;
    });
}

// Runs `handle` on the first modal dialog that appears while the caller is blocked in it. The
// returned flag says whether a dialog was seen.
inline std::shared_ptr<bool> onNextDialog(std::function<void(QWidget*)> handle) {
    auto seen = std::make_shared<bool>(false);
    auto* timer = new QTimer(qApp);
    auto* waited = new QElapsedTimer;
    waited->start();
    QObject::connect(timer, &QTimer::timeout, timer, [timer, waited, seen, handle] {
        QWidget* dialog = QApplication::activeModalWidget();
        if (dialog == nullptr && waited->elapsed() < 4000 * kTimeScale) return;
        timer->stop();
        timer->deleteLater();
        delete waited;
        if (dialog == nullptr) return;
        *seen = true;
        handle(dialog);
    });
    timer->start(5);
    return seen;
}

// Clicks the button of a dialog whose text starts with `text`, ignoring mnemonics.
inline bool clickButton(QWidget* dialog, const QString& text) {
    for (QAbstractButton* button : dialog->findChildren<QAbstractButton*>()) {
        QString label = button->text();
        label.remove(QLatin1Char('&'));
        if (label.startsWith(text)) {
            button->click();
            return true;
        }
    }
    return false;
}

}  // namespace tide::test
